// SPDX-License-Identifier: GPL-3.0-or-later
// The emulator's headers before any X header: X's macros (None, Status,
// Bool) would break them.
#include "app/application.hpp"
#include "app/printer_look.hpp"
#include "config/profile.hpp"
#include "tray/output_tray.hpp"
#include "tray/paper.hpp"
#include "tray/tray_render.hpp"
#include "tray/tray_view.hpp"
#include "util/strings.hpp"

#include "frontend/motif/motif_output_tray.hpp"
#include "frontend/motif/motif_printer_fonts.hpp"
#include "frontend/motif/motif_util.hpp"

#include <Xm/DrawingA.h>
#include <Xm/Form.h>
#include <Xm/Label.h>
#include <Xm/List.h>
#include <Xm/Protocols.h>
#include <Xm/PushB.h>
#include <Xm/RowColumn.h>
#include <Xm/ScrolledW.h>
#include <Xm/ToggleB.h>
#include <X11/Shell.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <fcntl.h>
#include <fontconfig/fontconfig.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <mutex>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <ostream>
#include <set>
#include <thread>

namespace em34xx::motif {

namespace {

// --- Small helpers ----------------------------------------------------------------

// A pixmap of `w` x `h` pixels whose colour `rgb(x, y)` gives as 0xRRGGBB,
// in the server's TrueColor format (motif_screen.cpp's assumption).
template <class F>
Pixmap make_pixmap(Widget on, int w, int h, F rgb) {
    Display* dpy = XtDisplay(on);
    const int screen = DefaultScreen(dpy);
    Visual* vis = DefaultVisual(dpy, screen);
    const int depth = DefaultDepth(dpy, screen);
    XImage* xi = XCreateImage(dpy, vis, unsigned(depth), ZPixmap, 0, nullptr, unsigned(w), unsigned(h), 32, 0);
    if (!xi) return 0;
    xi->data = static_cast<char*>(std::malloc(size_t(xi->bytes_per_line) * size_t(h)));
    if (!xi->data) {
        XDestroyImage(xi);
        return 0;
    }
    auto shift_of = [](unsigned long mask) {
        int top = 0;
        while (top < 63 && (mask >> top) > 1) ++top;
        return top - 7;   // where the channel's top bit goes; negative when narrower than 8 bits
    };
    const unsigned long mr = vis->red_mask, mg = vis->green_mask, mb = vis->blue_mask;
    const int sr = shift_of(mr), sg = shift_of(mg), sb = shift_of(mb);
    auto place = [](unsigned long c, int shift, unsigned long mask) {
        return (shift >= 0 ? c << shift : c >> -shift) & mask;
    };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t c = rgb(x, y);
            XPutPixel(xi, x, y,
                      place((c >> 16) & 0xFF, sr, mr) | place((c >> 8) & 0xFF, sg, mg) | place(c & 0xFF, sb, mb));
        }
    Pixmap pm = XCreatePixmap(dpy, RootWindow(dpy, screen), unsigned(w), unsigned(h), unsigned(depth));
    GC gc = XCreateGC(dpy, pm, 0, nullptr);
    XPutImage(dpy, pm, gc, xi, 0, 0, 0, 0, unsigned(w), unsigned(h));
    XFreeGC(dpy, gc);
    XDestroyImage(xi);   // frees data
    return pm;
}

// Characters (not bytes) in UTF-8 text, for lining up the list's columns.
size_t text_width(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

// `s` cut to `width` characters ("..." at the end when cut) and padded.
std::string column(const std::string& s, size_t width) {
    std::string out;
    if (text_width(s) > width) {
        size_t chars = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            const unsigned char c = (unsigned char)s[i];
            if ((c & 0xC0) != 0x80) {
                if (chars == width - 3) break;
                ++chars;
            }
            out += char(c);
        }
        out += "...";
    } else {
        out = s;
    }
    out.append(width - text_width(out), ' ');
    return out;
}

// A program's output for a message: lines kept, other control characters
// made '?'.
std::string printable_lines(const std::string& text) {
    std::string out = text;
    for (char& c : out)
        if ((static_cast<unsigned char>(c) < 0x20 && c != '\n') || c == 0x7F) c = '?';
    return out;
}

// A monospaced family with a bold face, for the job list: the system's
// "monospace" when it has one (DejaVu Sans Mono on most Linux desktops),
// else the first of some common ones that does. `bold` false (and
// "Monospace") when none has.
std::string list_family(bool& bold) {
    static const char* const kTry[] = {"monospace", "DejaVu Sans Mono", "Liberation Mono", "Noto Sans Mono",
                                       "Courier New", "Menlo", "Courier"};
    for (const char* want : kTry) {
        FcPattern* pat = FcPatternCreate();
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(want));
        FcPatternAddInteger(pat, FC_WEIGHT, FC_WEIGHT_BOLD);
        FcConfigSubstitute(nullptr, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult result = FcResultNoMatch;
        FcPattern* match = FcFontMatch(nullptr, pat, &result);
        FcPatternDestroy(pat);
        if (!match) continue;
        FcChar8* family = nullptr;
        int weight = 0, spacing = 0;
        std::string got;
        if (FcPatternGetString(match, FC_FAMILY, 0, &family) == FcResultMatch && family)
            got = reinterpret_cast<const char*>(family);
        // A face of its own: fontconfig's synthetic emboldening (which
        // also reports the weight as bold) is not what Motif asks for.
        FcBool embolden = FcFalse;
        const bool synthetic = FcPatternGetBool(match, FC_EMBOLDEN, 0, &embolden) == FcResultMatch && embolden;
        const bool is_bold = FcPatternGetInteger(match, FC_WEIGHT, 0, &weight) == FcResultMatch &&
                             weight >= FC_WEIGHT_BOLD && !synthetic;
        const bool mono = FcPatternGetInteger(match, FC_SPACING, 0, &spacing) == FcResultMatch &&
                          spacing >= FC_MONO;
        FcPatternDestroy(match);
        // A named family must be the one found; "monospace" is whatever it is.
        const bool same = std::string(want) == "monospace" || strcasecmp(got.c_str(), want) == 0;
        if (!got.empty() && is_bold && mono && same) {
            bold = true;
            return got;
        }
    }
    bold = false;
    return "Monospace";
}

bool on_path(const char* program) {
    const char* path = std::getenv("PATH");
    if (!path) return false;
    const std::string p = path;
    size_t start = 0;
    while (start <= p.size()) {
        const size_t end = p.find(':', start);
        const std::string dir = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty() && access((dir + "/" + program).c_str(), X_OK) == 0) return true;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

std::string home_folder() {
    const char* home = std::getenv("HOME");
    return home && *home ? std::string(home) : std::string("/");
}

// --- PostScript -------------------------------------------------------------------

struct Paper {
    const char* name;
    double width, height;   // points
};
const Paper kPapers[] = {{"Letter", 612, 792}, {"A4", 595, 842}, {"Legal", 612, 1008}};
constexpr int kPaperCount = int(sizeof kPapers / sizeof kPapers[0]);

// The system's paper: $PAPERSIZE or /etc/papersize (libpaper), else Letter.
int default_paper() {
    std::string name;
    if (const char* env = std::getenv("PAPERSIZE"); env && *env) {
        name = env;
    } else {
        std::ifstream in("/etc/papersize");
        std::string line;
        while (std::getline(in, line))
            if (!line.empty() && line[0] != '#') {
                name = line;
                break;
            }
    }
    for (char& c : name) c = char(std::tolower((unsigned char)c));
    if (name.find("a4") != std::string::npos) return 1;
    if (name.find("legal") != std::string::npos) return 2;
    return 0;
}

// PostScript's RunLengthEncode: runs of 2 to 128 equal bytes as a count and
// the byte, the rest as literal stretches of up to 128; 128 ends the data.
std::vector<uint8_t> run_length(const std::vector<uint8_t>& in) {
    std::vector<uint8_t> out;
    out.reserve(in.size() / 4 + 16);
    size_t i = 0;
    const size_t n = in.size();
    while (i < n) {
        size_t run = 1;
        while (i + run < n && run < 128 && in[i + run] == in[i]) ++run;
        if (run >= 2) {
            out.push_back(uint8_t(257 - run));
            out.push_back(in[i]);
            i += run;
            continue;
        }
        const size_t start = i;
        size_t len = 0;
        while (i < n && len < 128) {
            if (i + 1 < n && in[i + 1] == in[i]) break;   // a run starts here
            ++i;
            ++len;
        }
        out.push_back(uint8_t(len - 1));
        out.insert(out.end(), in.begin() + std::ptrdiff_t(start), in.begin() + std::ptrdiff_t(start + len));
    }
    out.push_back(128);
    return out;
}

// ASCII85, lines of at most 72 characters, ending "~>". No line starts with
// '%' (a spooler could take it for a DSC comment): a space goes first.
void write_ascii85(std::ostream& out, const std::vector<uint8_t>& data) {
    std::string line;
    auto put = [&](const char* s, size_t len) {
        for (size_t k = 0; k < len; ++k) {
            if (line.empty() && s[k] == '%') line += ' ';
            line += s[k];
            if (line.size() >= 72) {
                out << line << '\n';
                line.clear();
            }
        }
    };
    auto encode = [](uint32_t v, char* c) {
        for (int k = 4; k >= 0; --k) {
            c[k] = char('!' + v % 85);
            v /= 85;
        }
    };
    size_t i = 0;
    for (; i + 4 <= data.size(); i += 4) {
        const uint32_t v = (uint32_t(data[i]) << 24) | (uint32_t(data[i + 1]) << 16) |
                           (uint32_t(data[i + 2]) << 8) | uint32_t(data[i + 3]);
        if (v == 0) {
            put("z", 1);
            continue;
        }
        char c[5];
        encode(v, c);
        put(c, 5);
    }
    if (const size_t rest = data.size() - i) {
        uint32_t v = 0;
        for (size_t k = 0; k < 4; ++k) v = (v << 8) | (k < rest ? data[i + k] : 0);
        char c[5];
        encode(v, c);
        put(c, rest + 1);
    }
    put("~>", 2);
    if (!line.empty()) out << line << '\n';
}

// A DSC text value: printable ASCII in parentheses, the specials escaped.
std::string ps_string(const std::string& s) {
    std::string out = "(";
    for (unsigned char c : s) {
        if (c == '(' || c == ')' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c >= 0x20 && c < 0x7F) {
            out += char(c);
        } else {
            out += '?';
        }
    }
    return out + ")";
}

// Pages as images on the paper, one per sheet, each fitted to the sheet
// less a margin with its aspect kept (as em34xx-qt fits a page to its
// printer's page); a landscape page turned onto the sheet. Level 2.
class PostScriptWriter {
public:
    PostScriptWriter(std::ostream& out, const Paper& paper, const std::string& title) : out_(out), paper_(paper) {
        const long w = long(paper_.width), h = long(paper_.height);
        out_ << "%!PS-Adobe-3.0\n"
             << "%%Creator: em34xx-motif\n"
             << "%%Title: " << ps_string(title) << "\n"
             << "%%LanguageLevel: 2\n"
             << "%%BoundingBox: 0 0 " << w << ' ' << h << "\n"
             << "%%DocumentMedia: " << paper_.name << ' ' << w << ' ' << h << " 0 () ()\n"
             << "%%Pages: (atend)\n"
             << "%%EndComments\n"
             << "%%BeginSetup\n"
             // A printer without the size keeps its own paper.
             << "mark { << /PageSize [" << w << ' ' << h << "] >> setpagedevice } stopped cleartomark\n"
             << "%%EndSetup\n";
    }

    void page(const pcl::Page& page, PaperStyle style, int number, pcl::FontProvider* fonts) {
        ++pages_;
        const bool landscape = is_landscape(page);
        const double margin = 18;   // a quarter of an inch: most printers' unprintable edge
        const double W = paper_.width, H = paper_.height;
        double aw = W - 2 * margin, ah = H - 2 * margin;   // the area, in the page's own orientation
        if (landscape) std::swap(aw, ah);
        const double dpi = page.dpi > 0 ? page.dpi : 300;
        const double iw = page.width * 72.0 / dpi, ih = page.height * 72.0 / dpi;
        const double s = std::min(aw / iw, ah / ih);
        const double dw = iw * s, dh = ih * s;
        out_ << "%%Page: " << pages_ << ' ' << pages_ << "\n"
             << "%%PageOrientation: " << (landscape ? "Landscape" : "Portrait") << "\n"
             << "save\n";
        if (landscape) out_ << W << " 0 translate 90 rotate\n";   // the page's top along the sheet's left edge
        // From the top left corner of the area, like a print dialog's viewport.
        out_ << margin << ' ' << (margin + ah - dh) << " translate " << dw << ' ' << dh << " scale\n";
        std::vector<uint8_t> data;
        int w = 0, h = 0;
        if (page.fanfold) {
            // Listing paper in colour, at two thirds of the printer's
            // resolution (200 dpi): the form's bands need no more.
            const RgbImage rgb = page_on_paper(page, style, number, fonts, std::max(1, page.width * 2 / 3),
                                               std::max(1, page.height * 2 / 3));
            w = rgb.width;
            h = rgb.height;
            data = rgb.rgb;
            out_ << "/DeviceRGB setcolorspace\n<< /ImageType 1 /Width " << w << " /Height " << h
                 << " /BitsPerComponent 8 /Decode [0 1 0 1 0 1]";
        } else {
            // The LaserJet is bilevel: one bit a dot, 1 = paper.
            w = page.width;
            h = page.height;
            const size_t row = size_t(w + 7) / 8;
            data.assign(row * size_t(h), 0);
            for (int y = 0; y < h; ++y) {
                const uint8_t* src = page.pixels.data() + size_t(y) * size_t(w);
                uint8_t* dst = data.data() + size_t(y) * row;
                for (int x = 0; x < w; ++x)
                    if (src[x] >= 128) dst[x >> 3] = uint8_t(dst[x >> 3] | (0x80 >> (x & 7)));
            }
            out_ << "/DeviceGray setcolorspace\n<< /ImageType 1 /Width " << w << " /Height " << h
                 << " /BitsPerComponent 1 /Decode [0 1]";
        }
        out_ << " /ImageMatrix [" << w << " 0 0 " << -h << " 0 " << h << "]"
             << " /DataSource currentfile /ASCII85Decode filter /RunLengthDecode filter >> image\n";
        write_ascii85(out_, run_length(data));
        out_ << "restore\nshowpage\n";
    }

    void finish() {
        out_ << "%%Trailer\n%%Pages: " << pages_ << "\n%%EOF\n";
        out_.flush();
    }
    int pages() const { return pages_; }

private:
    std::ostream& out_;
    Paper paper_;
    int pages_ = 0;
};

// --- Printing ---------------------------------------------------------------------

struct PrintSettings {
    bool to_command = true;
    std::string command;
    std::string file;
    int paper = -1;
};

// What the Print dialog was last given (for the run of the program).
PrintSettings& print_settings() {
    static PrintSettings s;
    if (s.command.empty()) s.command = on_path("lpr") || !on_path("lp") ? "lpr" : "lp";
    if (s.file.empty()) s.file = home_folder() + "/em34xx-printout.ps";
    if (s.paper < 0) s.paper = default_paper();
    return s;
}

// One print: rendered, written as PostScript and sent on its own thread;
// the UI polls `done` and reports `error`.
struct PrintTask {
    std::shared_ptr<OutputTray> tray;
    std::vector<std::string> ids;     // oldest first
    std::vector<PrinterLook> looks;   // of each id
    std::string title;
    PrintSettings settings;
    std::string error;   // set before done
    std::atomic<bool> done{false};
    std::thread thread;
    // The print command's process group while it runs (0 otherwise), so
    // that quitting can stop one that hangs; under the mutex, and cleared
    // before the child is reaped so its id is never another process's.
    std::mutex child_mutex;
    pid_t child = 0;
    std::atomic<bool> cancelled{false};
};

// Run `command` (through /bin/sh, in a process group of its own recorded in
// `t`) with the file `input` on its standard input; false with what it said
// when it fails.
bool run_print_command(PrintTask& t, const std::string& command, const std::string& input, std::string& error) {
    if (t.cancelled.load()) {
        error = "Printing was cancelled.";
        return false;
    }
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        error = std::string("Cannot start the print command: ") + std::strerror(errno);
        return false;
    }
    const int in = open(input.c_str(), O_RDONLY);
    if (in < 0) {
        error = "Cannot read " + input + ": " + std::strerror(errno);
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    const pid_t child = fork();
    if (child == 0) {
        // Only async-signal-safe calls here: the parent has threads.
        setpgid(0, 0);
        dup2(in, 0);
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        close(in);
        close(pipefd[0]);
        close(pipefd[1]);
        execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(in);
    close(pipefd[1]);
    if (child < 0) {
        error = std::string("Cannot start the print command: ") + std::strerror(errno);
        close(pipefd[0]);
        return false;
    }
    setpgid(child, child);   // also here: no race with a kill before the child's own call
    {
        std::lock_guard<std::mutex> lock(t.child_mutex);
        t.child = child;
    }
    std::string said;
    char buf[512];
    for (;;) {
        const ssize_t n = read(pipefd[0], buf, sizeof buf);
        if (n > 0) {
            if (said.size() < 4000) said.append(buf, size_t(n));
        } else if (n == 0 || errno != EINTR) {
            break;
        }
    }
    close(pipefd[0]);
    // Wait for the end without reaping, forget the id, then reap.
    siginfo_t info{};
    while (waitid(P_PID, id_t(child), &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {
    }
    {
        std::lock_guard<std::mutex> lock(t.child_mutex);
        t.child = 0;
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) return true;
    while (!said.empty() && (said.back() == '\n' || said.back() == ' ')) said.pop_back();
    error = "The print command \"" + printable(command) + "\" failed";
    if (WIFEXITED(status)) error += format(" (exit status %d)", WEXITSTATUS(status));
    else if (WIFSIGNALED(status)) error += format(" (signal %d)", WTERMSIG(status));
    error += said.empty() ? std::string(".") : ":\n\n" + printable_lines(said);
    return false;
}

void run_print(PrintTask& t) {
    std::string path = t.settings.file;
    bool temp = false;
    if (t.settings.to_command) {
        const char* dir = std::getenv("TMPDIR");
        const std::string tmpl = std::string(dir && *dir ? dir : "/tmp") + "/em34xx-print-XXXXXX";
        std::vector<char> name(tmpl.begin(), tmpl.end());
        name.push_back('\0');
        const int fd = mkstemp(name.data());
        if (fd < 0) {
            t.error = std::string("Cannot make a temporary file for printing: ") + std::strerror(errno);
            return;
        }
        close(fd);
        path = name.data();
        temp = true;
    }
    struct RemoveAfter {
        std::string path;
        bool on;
        ~RemoveAfter() {
            if (on) std::remove(path.c_str());
        }
    } remove_after{path, temp};
    std::ofstream out(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
    if (!out) {
        t.error = "Cannot write " + printable(path) + ": " + std::strerror(errno);
        return;
    }
    const Paper& paper = kPapers[std::clamp(t.settings.paper, 0, kPaperCount - 1)];
    PostScriptWriter ps(out, paper, t.title);
    MotifPrinterFonts fonts;   // its own: the preview's may be choosing another session's faces
    for (size_t j = 0; j < t.ids.size(); ++j) {
        fonts.set_choice(t.looks[j].fonts);
        std::vector<pcl::Page> pages;
        std::string error;
        if (!TrayPreview::render(*t.tray, t.ids[j], &fonts, pages, error)) {
            t.error = error;
            return;
        }
        int number = 0;
        for (const pcl::Page& page : pages) ps.page(page, t.looks[j].paper, ++number, &fonts);
    }
    ps.finish();
    out.close();
    if (!out) {
        t.error = "Cannot write " + printable(path) + ".";
        return;
    }
    if (ps.pages() == 0) {
        t.error = "The selected printouts have no pages to print.";
        return;
    }
    if (t.settings.to_command) run_print_command(t, t.settings.command, path, t.error);
}

std::vector<std::shared_ptr<PrintTask>>& print_tasks() {
    static std::vector<std::shared_ptr<PrintTask>> tasks;
    return tasks;
}

Widget report_owner();

// Finished prints: joined, and their errors reported.
void poll_prints() {
    auto& tasks = print_tasks();
    std::vector<std::shared_ptr<PrintTask>> finished;
    for (auto it = tasks.begin(); it != tasks.end();) {
        if ((*it)->done.load()) {
            (*it)->thread.join();
            finished.push_back(*it);
            it = tasks.erase(it);
        } else {
            ++it;
        }
    }
    if (!tasks.empty()) after(200, poll_prints);
    for (const auto& t : finished)
        if (!t->error.empty() && !quitting()) error_box(report_owner(), t->error);
}

void start_print(std::shared_ptr<PrintTask> task) {
    const bool first = print_tasks().empty();
    PrintTask* t = task.get();
    task->thread = std::thread([t] {
        try {
            run_print(*t);
        } catch (const std::exception& e) {
            t->error = std::string("Printing failed: ") + e.what();
        } catch (...) {
            t->error = "Printing failed.";
        }
        t->done.store(true);
    });
    print_tasks().push_back(std::move(task));
    if (first) after(200, poll_prints);
}

// --- The window ---------------------------------------------------------------------

void close_window();

class TrayWindow {
public:
    TrayWindow(Widget owner, Application& app) : app_(app), preview_(&fonts_) {
        Widget main = shell_of(owner);
        Display* dpy = XtDisplay(main);
        // Beside the terminal when the screen has room, else over its right.
        Position mx = 0, my = 0;
        Dimension mw = 0;
        XtVaGetValues(main, XmNx, &mx, XmNy, &my, XmNwidth, &mw, NULL);
        const int sw = DisplayWidth(dpy, DefaultScreen(dpy));
        const int width = std::min(1000, sw), height = 640;
        const int x = std::max(0, std::min(int(mx) + int(mw) + 10, sw - width));
        shell_ = XtVaCreatePopupShell("outputTray", transientShellWidgetClass, main, XmNtitle, "Output Tray",
                                      XmNtransientFor, main, XmNdeleteResponse, XmDO_NOTHING, XmNx, Position(x), XmNy,
                                      my, XmNwidth, Dimension(width), XmNheight, Dimension(height), NULL);
        const Atom wm_delete = XmInternAtom(dpy, const_cast<char*>("WM_DELETE_WINDOW"), False);
        XmAddWMProtocolCallback(shell_, wm_delete, on_wm_close, this);

        Widget form = XtVaCreateWidget("form", xmFormWidgetClass, shell_, XmNmarginWidth, 8, XmNmarginHeight, 8,
                                       XmNfractionBase, 100, NULL);

        // The buttons along the bottom, Close at the right.
        Widget close = button(form, "Close", [] { close_window(); }, "close");
        XtVaSetValues(close, XmNbottomAttachment, XmATTACH_FORM, XmNrightAttachment, XmATTACH_FORM, NULL);
        Widget row = hbox(form, "buttons");
        XtVaSetValues(row, XmNbottomAttachment, XmATTACH_FORM, XmNleftAttachment, XmATTACH_FORM, NULL);
        print_ = button(row, "Print...", [this] { print(); }, "print");
        save_ = button(row, "Save Raw...", [this] { save_raw(); }, "saveRaw");
        read_ = button(row, "Mark Read", [this] { mark(false); }, "markRead");
        unread_ = button(row, "Mark Unread", [this] { mark(true); }, "markUnread");
        delete_ = button(row, "Delete", [this] { remove(); }, "delete");
        clear_ = button(row, "Clear Tray...", [this] { clear(); }, "clear");
        const std::pair<Widget, KeySym> mnemonics[] = {{print_, XK_P},  {save_, XK_S},   {read_, XK_R},
                                                       {unread_, XK_U}, {delete_, XK_D}, {clear_, XK_T}};
        for (const auto& m : mnemonics) XtVaSetValues(m.first, XmNmnemonic, m.second, NULL);

        // The jobs, left.
        list_ = list(form, 20, 60, true, "jobs");
        XtVaSetValues(list_outer(list_), XmNtopAttachment, XmATTACH_FORM, XmNleftAttachment, XmATTACH_FORM,
                      XmNrightAttachment, XmATTACH_POSITION, XmNrightPosition, 55, XmNbottomAttachment,
                      XmATTACH_WIDGET, XmNbottomWidget, row, XmNbottomOffset, 8, NULL);
        set_render_table();
        on(list_, XmNextendedSelectionCallback, [this] { selection_changed(); });
        on(list_, XmNbrowseSelectionCallback, [this] { selection_changed(); });
        XtAddEventHandler(list_, KeyPressMask, False, on_list_key, this);

        // Page navigation over the page, right.
        Widget nav = XtVaCreateManagedWidget("nav", xmFormWidgetClass, form, XmNtopAttachment, XmATTACH_FORM,
                                             XmNleftAttachment, XmATTACH_WIDGET, XmNleftWidget, list_outer(list_),
                                             XmNleftOffset, 8, XmNrightAttachment, XmATTACH_FORM, NULL);
        // The label first: siblings created later stack above it, so while
        // the form lays a new text out the label never covers a button.
        // Its width is the form's to set, not the text's.
        page_label_ = label(nav, "", "pageLabel");
        prev_ = button(nav, "< Previous", [this] { turn(-1); }, "previous");
        next_ = button(nav, "Next >", [this] { turn(+1); }, "next");
        XtVaSetValues(prev_, XmNleftAttachment, XmATTACH_FORM, XmNtopAttachment, XmATTACH_FORM, NULL);
        XtVaSetValues(next_, XmNrightAttachment, XmATTACH_FORM, XmNtopAttachment, XmATTACH_FORM, NULL);
        XtVaSetValues(page_label_, XmNalignment, XmALIGNMENT_CENTER, XmNrecomputeSize, False, XmNleftAttachment,
                      XmATTACH_WIDGET, XmNleftWidget, prev_, XmNrightAttachment, XmATTACH_WIDGET, XmNrightWidget,
                      next_, XmNtopAttachment, XmATTACH_FORM, XmNbottomAttachment, XmATTACH_FORM, NULL);

        scroll_ = XtVaCreateManagedWidget(
            "pageView", xmScrolledWindowWidgetClass, form, XmNscrollingPolicy, XmAUTOMATIC, XmNscrollBarDisplayPolicy,
            XmAS_NEEDED, XmNtopAttachment, XmATTACH_WIDGET, XmNtopWidget, nav, XmNtopOffset, 4, XmNleftAttachment,
            XmATTACH_WIDGET, XmNleftWidget, list_outer(list_), XmNleftOffset, 8, XmNrightAttachment, XmATTACH_FORM,
            XmNbottomAttachment, XmATTACH_WIDGET, XmNbottomWidget, row, XmNbottomOffset, 8, NULL);
        // A dark surround, as em34xx-qt's.
        Pixel dark = 0;
        XtVaGetValues(row, XmNbottomShadowColor, &dark, NULL);
        Widget clip = nullptr;
        XtVaGetValues(scroll_, XmNclipWindow, &clip, NULL);
        if (clip) XtVaSetValues(clip, XmNbackground, dark, NULL);
        area_ = XtVaCreateManagedWidget("page", xmDrawingAreaWidgetClass, scroll_, XmNwidth, 10, XmNheight, 10,
                                        XmNmarginWidth, 0, XmNmarginHeight, 0, XmNresizePolicy, XmRESIZE_NONE,
                                        XmNbackground, dark, XmNtraversalOn, False, NULL);
        XtAddCallback(area_, XmNexposeCallback, on_expose, this);
        XtAddEventHandler(scroll_, StructureNotifyMask, False, on_configure, this);

        XtManageChild(form);
        XtRealizeWidget(shell_);
        poll();
        update_buttons();
        timer_ = XtAppAddTimeOut(ui().app, 250, on_timer, this);
    }

    ~TrayWindow() {
        if (timer_) XtRemoveTimeOut(timer_);
        Display* dpy = XtDisplay(shell_);
        if (pixmap_) XFreePixmap(dpy, pixmap_);
        if (gc_) XFreeGC(dpy, gc_);
        XtDestroyWidget(shell_);
    }
    TrayWindow(const TrayWindow&) = delete;
    TrayWindow& operator=(const TrayWindow&) = delete;

    Widget shell() const { return shell_; }

    void show() {
        XtPopup(shell_, XtGrabNone);
        XRaiseWindow(XtDisplay(shell_), XtWindow(shell_));
    }

    void set_printer_lookup(std::function<ProfilePrinter(const std::string&)> f) {
        printer_for_ = std::move(f);
        refresh_look();
    }

    void refresh_look() {
        if (preview_.id().empty()) return;
        look_ = look_for(preview_.id());
        fonts_.set_choice(look_.fonts);
        preview_.show(tray_, preview_.id());   // rendered again with the fonts
    }

private:
    static void on_wm_close(Widget, XtPointer, XtPointer) { close_window(); }

    static void on_timer(XtPointer data, XtIntervalId*) {
        auto* w = static_cast<TrayWindow*>(data);
        w->timer_ = 0;
        guarded(w->shell_, [w] { w->poll(); });
        w->timer_ = XtAppAddTimeOut(ui().app, 250, on_timer, w);
    }

    static void on_list_key(Widget, XtPointer data, XEvent* e, Boolean*) {
        if (e->type != KeyPress) return;
        const KeySym k = XLookupKeysym(&e->xkey, 0);
        if (k == XK_Delete || k == XK_KP_Delete) {
            auto* w = static_cast<TrayWindow*>(data);
            guarded(w->shell_, [w] { w->remove(); });
        }
    }

    static void on_configure(Widget, XtPointer data, XEvent* e, Boolean*) {
        if (e->type != ConfigureNotify) return;
        auto* w = static_cast<TrayWindow*>(data);
        if (e->xconfigure.width != w->view_width_) {
            w->view_width_ = e->xconfigure.width;
            guarded(w->shell_, [w] { w->show_page(); });
        }
    }

    static void on_expose(Widget area, XtPointer data, XtPointer) {
        auto* w = static_cast<TrayWindow*>(data);
        if (!w->pixmap_ || !XtIsRealized(area)) return;
        Display* dpy = XtDisplay(area);
        if (!w->gc_) w->gc_ = XCreateGC(dpy, XtWindow(area), 0, nullptr);
        XCopyArea(dpy, w->pixmap_, XtWindow(area), w->gc_, 0, 0, unsigned(w->pixmap_w_), unsigned(w->pixmap_h_), 0,
                  0);
    }

    // A monospaced list, so the columns line up; unread jobs in bold (or
    // marked "*" when no monospaced family here has a bold face).
    void set_render_table() {
        const std::string family = list_family(bold_);
        XmRendition r[2];
        for (int i = 0; i < 2; ++i) {
            Arg args[5];
            Cardinal n = 0;
            // XmNfont NULL: a font resource from the user's X resources (a CDE/VUE
            // .Xdefaults' font sets) would otherwise land in the rendition beside
            // fontType Xft, and Motif measures that bitmap font as an Xft one: SIGSEGV.
            XtSetArg(args[n], XmNfont, nullptr); ++n;
            XtSetArg(args[n], XmNfontType, XmFONT_IS_XFT); ++n;
            XtSetArg(args[n], XmNfontName, family.c_str()); ++n;
            XtSetArg(args[n], XmNfontSize, 9); ++n;
            if (i && bold_) {
                XtSetArg(args[n], XmNfontStyle, "Bold"); ++n;
            }
            r[i] = XmRenditionCreate(list_, const_cast<char*>(i ? "trayBold" : "trayNormal"), args, n);
        }
        XmRenderTable rt = XmRenderTableAddRenditions(nullptr, r, 2, XmMERGE_REPLACE);
        XtVaSetValues(list_, XmNrenderTable, rt, NULL);
        XmRenderTableFree(rt);
        XmRenditionFree(r[0]);
        XmRenditionFree(r[1]);
    }

    std::vector<std::string> selected_ids() const {
        std::vector<std::string> ids;
        for (int i : list_selection(list_))
            if (i >= 0 && size_t(i) < row_ids_.size()) ids.push_back(row_ids_[size_t(i)]);
        return ids;
    }

    // The tray the application points at now (a profile switch changes it),
    // and its list when it changed.
    void poll() {
        std::shared_ptr<OutputTray> tray = app_.output_tray();
        if (tray != tray_) {
            tray_ = tray;
            seen_ = 0;
            preview_.show(nullptr, "");
            const std::string title = tray_ ? "Output Tray - " + printable(tray_->dir()) : std::string("Output Tray");
            XtVaSetValues(shell_, XmNtitle, title.c_str(), NULL);
            if (!tray_) fill();
        }
        if (tray_ && tray_->generation() != seen_) {
            seen_ = tray_->generation();
            fill();
        }
        if (preview_.generation() != preview_seen_) {
            preview_seen_ = preview_.generation();
            page_ = 0;
            show_page();
        }
    }

    void fill() {
        const std::vector<std::string> keep = selected_ids();
        const std::set<std::string> selected(keep.begin(), keep.end());
        int top = 1;
        XtVaGetValues(list_, XmNtopItemPosition, &top, NULL);
        const auto rows = tray_ ? tray_rows(tray_->jobs()) : std::vector<TrayRow>();
        XmListDeleteAllItems(list_);
        row_ids_.clear();
        std::vector<XmString> items;
        for (const TrayRow& r : rows) {
            const std::string mark = bold_ ? "" : r.unread ? "* " : "  ";
            const std::string text = mark + column(r.when, 16) + "  " + column(printable(r.title), 24) + "  " +
                                     column(r.pages, 8) + "  " + printable(r.source);
            items.push_back(XmStringGenerate(const_cast<char*>(text.c_str()), nullptr, XmCHARSET_TEXT,
                                             const_cast<char*>(r.unread ? "trayBold" : "trayNormal")));
            row_ids_.push_back(r.id);
        }
        if (!items.empty()) XmListAddItems(list_, items.data(), int(items.size()), 0);
        for (XmString s : items) XmStringFree(s);
        // XmListSelectPos adds to the selection in multiple selection mode.
        unsigned char policy = XmEXTENDED_SELECT;
        XtVaGetValues(list_, XmNselectionPolicy, &policy, NULL);
        XtVaSetValues(list_, XmNselectionPolicy, XmMULTIPLE_SELECT, NULL);
        for (size_t i = 0; i < rows.size(); ++i)
            if (selected.count(rows[i].id)) XmListSelectPos(list_, int(i) + 1, False);
        XtVaSetValues(list_, XmNselectionPolicy, policy, NULL);
        if (!rows.empty()) XmListSetPos(list_, std::clamp(top, 1, int(rows.size())));
        update_buttons();
        // A job shown in the preview that is no longer selected (deleted):
        // show nothing. The selection after the reload, not before it.
        const std::vector<std::string> now = selected_ids();
        if (!preview_.id().empty() && std::find(now.begin(), now.end(), preview_.id()) == now.end())
            selection_changed();
    }

    // The printer settings of printout `id`; the defaults without a lookup.
    PrinterLook look_for(const std::string& id) const {
        TrayJob job;
        if (!printer_for_ || !tray_ || id.empty() || !tray_->find(id, job)) return PrinterLook();
        return printer_look(printer_for_(job.source));
    }

    void selection_changed() {
        const std::vector<std::string> ids = selected_ids();
        update_buttons();
        const std::string id = ids.size() == 1 ? ids[0] : std::string();
        if (id == preview_.id()) {
            show_page();   // "n jobs selected" may have changed
            return;
        }
        look_ = look_for(id);
        fonts_.set_choice(look_.fonts);
        preview_.show(tray_, id);
        if (!id.empty() && tray_) {
            TrayJob job;
            std::string error;
            if (tray_->find(id, job) && job.unread) tray_->set_unread({id}, false, error);   // read once shown
        }
    }

    void update_buttons() {
        const size_t n = list_selection(list_).size();
        set_sensitive(print_, n > 0);
        set_sensitive(save_, n == 1);
        set_sensitive(read_, n > 0);
        set_sensitive(unread_, n > 0);
        set_sensitive(delete_, n > 0);
        set_sensitive(clear_, !row_ids_.empty());
    }

    void turn(int by) {
        page_ += by;
        show_page();
    }

    void set_picture(Pixmap pm, int w, int h) {
        Display* dpy = XtDisplay(shell_);
        if (pixmap_) XFreePixmap(dpy, pixmap_);
        pixmap_ = pm;
        pixmap_w_ = pm ? w : 0;
        pixmap_h_ = pm ? h : 0;
        XtVaSetValues(area_, XmNwidth, Dimension(std::max(1, pixmap_w_)), XmNheight,
                      Dimension(std::max(1, pixmap_h_)), NULL);
        if (XtIsRealized(area_)) XClearArea(dpy, XtWindow(area_), 0, 0, 0, 0, True);
    }

    void show_page() {
        const auto state = preview_.state();
        const TrayPreview::Pages pages = preview_.pages();
        const int count = pages ? int(pages->size()) : 0;
        if (page_ >= count) page_ = count - 1;
        if (page_ < 0) page_ = 0;
        set_sensitive(prev_, page_ > 0);
        set_sensitive(next_, page_ + 1 < count);
        if (state == TrayPreview::State::Rendering) {
            set_label(page_label_, "Rendering...");
            set_picture(0, 0, 0);
            return;
        }
        if (state == TrayPreview::State::Failed) {
            set_label(page_label_, "Cannot show this job: " + printable(preview_.error()));
            set_picture(0, 0, 0);
            return;
        }
        if (!count) {
            const size_t n = list_selection(list_).size();
            set_label(page_label_, n > 1 ? format("%zu jobs selected", n) : std::string());
            set_picture(0, 0, 0);
            return;
        }
        set_label(page_label_, format("Page %d of %d", page_ + 1, count));
        // The view less a vertical scroll bar's width: a page taller than the
        // window gets one, and must not then need a horizontal one too.
        Dimension sw = 0, spacing = 0, shadow = 0, bar_w = 0;
        Widget bar = nullptr;
        XtVaGetValues(scroll_, XmNwidth, &sw, XmNspacing, &spacing, XmNshadowThickness, &shadow,
                      XmNverticalScrollBar, &bar, NULL);
        if (bar) XtVaGetValues(bar, XmNwidth, &bar_w, NULL);
        const int w = std::max(100, int(sw) - int(bar_w) - int(spacing) - 2 * int(shadow) - 4);
        const pcl::Page& page = (*pages)[size_t(page_)];
        const GreyImage g = scale_page(page, w, 1 << 20);
        if (g.width <= 0 || g.height <= 0) {
            set_picture(0, 0, 0);
            return;
        }
        if (page.fanfold) {
            // Listing paper under a fanfold page (tray/paper.hpp).
            const RgbImage rgb = page_on_paper(g, page, look_.paper, page_ + 1, &fonts_);
            const Pixmap pm = make_pixmap(area_, rgb.width, rgb.height, [&](int x, int y) {
                const uint8_t* p = rgb.rgb.data() + (size_t(y) * size_t(rgb.width) + size_t(x)) * 3;
                return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
            });
            set_picture(pm, rgb.width, rgb.height);
        } else {
            const Pixmap pm = make_pixmap(area_, g.width, g.height, [&](int x, int y) {
                const uint32_t v = g.pixels[size_t(y) * size_t(g.width) + size_t(x)];
                return (v << 16) | (v << 8) | v;
            });
            set_picture(pm, g.width, g.height);
        }
    }

    void mark(bool unread) {
        if (!tray_) return;
        std::string error;
        if (!tray_->set_unread(selected_ids(), unread, error)) error_box(shell_, error);
    }

    void remove() {
        const std::vector<std::string> ids = selected_ids();
        if (!tray_ || ids.empty()) return;
        const std::string q = ids.size() == 1 ? "Delete the selected printout?"
                                              : format("Delete the %zu selected printouts?", ids.size());
        if (!ask_yes_no(shell_, q, true, true)) return;
        std::string error;
        if (!tray_->remove(ids, error)) error_box(shell_, error);
    }

    void clear() {
        if (!tray_ || tray_->jobs().empty()) return;
        if (!ask_yes_no(shell_, format("Delete all %zu printouts in the tray?", tray_->jobs().size()), true, true))
            return;
        std::string error;
        if (!tray_->clear(error)) error_box(shell_, error);
    }

    void save_raw() {
        const std::vector<std::string> ids = selected_ids();
        TrayJob job;
        if (!tray_ || ids.size() != 1 || !tray_->find(ids[0], job)) return;
        static std::string last_dir;
        if (last_dir.empty()) last_dir = home_folder();
        const std::string path =
            choose_file(shell_, "Save Raw Printer Output", last_dir, "*.prn", true, tray_save_name(job));
        if (path.empty()) return;
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::u8path(path), ec) &&
            !ask_yes_no(shell_, printable(path) + " already exists. Replace it?", true, true))
            return;
        std::vector<uint8_t> bytes;
        std::string error;
        if (!tray_->read_job_bytes(job.id, bytes, error)) {
            error_box(shell_, error);
            return;
        }
        std::ofstream out(std::filesystem::u8path(path), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        out.close();
        if (!out) {
            error_box(shell_, "Cannot write " + printable(path));
            return;
        }
        last_dir = std::filesystem::u8path(path).parent_path().u8string();
    }

    // Where and how to print; false when cancelled.
    bool ask_print(size_t jobs, PrintSettings& s) {
        Dialog d(shell_, jobs == 1 ? std::string("Print Printout") : format("Print %zu Printouts", jobs), "print");
        Widget box = d.content();
        Widget cmd_t = toggle(box, "Print with a command (PostScript on its input):", s.to_command, "toCommand");
        Widget cmd_row = hbox(box, "commandRow");
        label(cmd_row, "    ");
        Widget cmd = text_field(cmd_row, s.command, 40, "command");
        Widget file_t = toggle(box, "Print to a PostScript file:", !s.to_command, "toFile");
        Widget file_row = hbox(box, "fileRow");
        label(file_row, "    ");
        Widget file = text_field(file_row, s.file, 40, "file");
        Widget browse = button(
            file_row, "Browse...",
            [&] {
                const std::filesystem::path cur = std::filesystem::u8path(field_text(file));
                std::string dir = cur.parent_path().u8string();
                if (dir.empty()) dir = home_folder();
                const std::string chosen =
                    choose_file(d.shell(), "Print to File", dir, "*.ps", true, cur.filename().u8string());
                if (!chosen.empty()) set_field_text(file, chosen);
            },
            "browse");
        for (Widget t : {cmd_t, file_t}) XtVaSetValues(t, XmNindicatorType, XmONE_OF_MANY, NULL);
        std::vector<std::string> papers;
        for (const Paper& p : kPapers) papers.push_back(p.name);
        Widget paper = option_menu(box, "Paper:", papers, std::clamp(s.paper, 0, kPaperCount - 1), nullptr, "paper");
        bool to_command = s.to_command;
        auto update = [&] {
            set_toggle(cmd_t, to_command);
            set_toggle(file_t, !to_command);
            set_sensitive(cmd, to_command);
            set_sensitive(file, !to_command);
            set_sensitive(browse, !to_command);
        };
        on(cmd_t, XmNvalueChangedCallback, [&] {
            to_command = true;
            update();
        });
        on(file_t, XmNvalueChangedCallback, [&] {
            to_command = false;
            update();
        });
        update();
        d.add_button(
            "Print", 1,
            [&] {
                if (to_command && field_text(cmd).find_first_not_of(" \t") == std::string::npos) {
                    error_box(d.shell(), "Enter the command that prints PostScript (for example lpr).");
                    return false;
                }
                if (!to_command) {
                    const std::string f = field_text(file);
                    std::error_code ec;
                    if (f.empty() || std::filesystem::is_directory(std::filesystem::u8path(f), ec)) {
                        error_box(d.shell(), "Enter the name of the PostScript file to write.");
                        return false;
                    }
                    if (std::filesystem::exists(std::filesystem::u8path(f), ec) &&
                        !ask_yes_no(d.shell(), printable(f) + " already exists. Replace it?", true, true))
                        return false;
                }
                return true;
            },
            true);
        d.add_button("Cancel", 0);
        d.set_cancel_result(0);
        d.set_initial_focus(to_command ? cmd : file);
        if (d.run() != 1) return false;
        s.to_command = to_command;
        s.command = field_text(cmd);
        s.file = field_text(file);
        s.paper = std::max(0, option_index(paper));
        return true;
    }

    // The selected jobs as PostScript, to a command or a file: each page
    // fitted to the paper, aspect kept. Rendered and sent on a worker thread.
    void print() {
        const std::vector<std::string> ids = selected_ids();
        if (!tray_ || ids.empty()) return;
        PrintSettings& s = print_settings();
        if (!ask_print(ids.size(), s)) return;
        auto task = std::make_shared<PrintTask>();
        task->tray = tray_;
        task->ids.assign(ids.rbegin(), ids.rend());   // oldest first: the order they were printed in
        for (const std::string& id : task->ids) task->looks.push_back(look_for(id));
        task->title = tray_print_title(*tray_, ids);
        task->settings = s;
        start_print(std::move(task));
    }

    Application& app_;
    std::shared_ptr<OutputTray> tray_;
    uint64_t seen_ = 0;
    std::function<ProfilePrinter(const std::string&)> printer_for_;
    PrinterLook look_;          // of the printout the preview shows
    MotifPrinterFonts fonts_;   // the host's faces (tray/host_fonts.hpp); before preview_, which uses them
    TrayPreview preview_;
    uint64_t preview_seen_ = 0;
    int page_ = 0;
    std::vector<std::string> row_ids_;   // the list's rows
    Widget shell_ = nullptr, list_ = nullptr, page_label_ = nullptr, prev_ = nullptr, next_ = nullptr;
    Widget scroll_ = nullptr, area_ = nullptr;
    Widget print_ = nullptr, save_ = nullptr, read_ = nullptr, unread_ = nullptr, delete_ = nullptr, clear_ = nullptr;
    Pixmap pixmap_ = 0;
    int pixmap_w_ = 0, pixmap_h_ = 0;
    GC gc_ = nullptr;
    int view_width_ = 0;
    bool bold_ = true;   // the list's font has a bold face
    XtIntervalId timer_ = 0;
};

std::unique_ptr<TrayWindow>& tray_window() {
    static std::unique_ptr<TrayWindow> window;   // one: em34xx-motif has one main window
    return window;
}

Widget report_owner() { return tray_window() ? tray_window()->shell() : nullptr; }

// The window's Close button or close box. Xt destroys its widgets at the
// end of the dispatch, so the callback that asked returns first.
void close_window() { tray_window().reset(); }

} // namespace

void show_output_tray(Widget owner, Application& app,
                      std::function<ProfilePrinter(const std::string& source)> printer_for) {
    std::unique_ptr<TrayWindow>& window = tray_window();
    if (!window) {
        window = std::make_unique<TrayWindow>(owner, app);
        window->set_printer_lookup(std::move(printer_for));
    }
    window->show();
}

void refresh_output_tray() {
    if (std::unique_ptr<TrayWindow>& window = tray_window()) window->refresh_look();
}

void close_output_tray() {
    close_window();
    // The main window goes: prints still running finish first (they hold
    // their tray and fonts), unreported. A print command still running
    // after 10 seconds (lpr waiting for a spooler) is stopped: SIGTERM to
    // its process group, SIGKILL 2 seconds later.
    using Clock = std::chrono::steady_clock;
    auto all_done = [] {
        for (const auto& t : print_tasks())
            if (!t->done.load()) return false;
        return true;
    };
    auto wait_until = [&](Clock::time_point deadline) {
        while (!all_done() && Clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    };
    auto stop = [](int sig) {
        for (const auto& t : print_tasks()) {
            t->cancelled = true;
            std::lock_guard<std::mutex> lock(t->child_mutex);
            if (t->child > 0) kill(-t->child, sig);
        }
    };
    wait_until(Clock::now() + std::chrono::seconds(10));
    if (!all_done()) {
        stop(SIGTERM);
        wait_until(Clock::now() + std::chrono::seconds(2));
        if (!all_done()) stop(SIGKILL);
    }
    for (const auto& t : print_tasks())
        if (t->thread.joinable()) t->thread.join();
    print_tasks().clear();
}

} // namespace em34xx::motif
