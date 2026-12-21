// SPDX-License-Identifier: GPL-3.0-or-later
#include "frontend/motif/motif_frontend.hpp"

#include "app/application.hpp"
#include "app/host_link.hpp"
#include "config/profile.hpp"
#include "em34xx_version.h"
#include "input/host_keymap.hpp"
#include "machine/emulator.hpp"
#include "models/model.hpp"
#include "present/burn_in.hpp"
#include "tray/output_tray.hpp"
#include "tray/tray_view.hpp"
#include "util/log.hpp"
#include "util/strings.hpp"
// X last: its macros (None, Status, Bool) would break the emulator's headers.
#include "frontend/motif/motif_dialogs.hpp"
#include "frontend/motif/motif_output_tray.hpp"
#include "frontend/motif/motif_screen.hpp"
#include "frontend/motif/motif_util.hpp"

#include <Xm/CascadeB.h>
#include <Xm/Form.h>
#include <Xm/Label.h>
#include <Xm/MainW.h>
#include <Xm/Protocols.h>
#include <Xm/PushB.h>
#include <Xm/RowColumn.h>
#include <Xm/Separator.h>
#include <Xm/ToggleB.h>
#include <X11/Shell.h>
#include <X11/keysym.h>

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace em34xx {

using namespace motif;

namespace {

using steady = std::chrono::steady_clock;

// Quit requests, signals, title and status note.
constexpr unsigned long kHousekeepingMs = 100;
// Session status, deferred trust prompts, the tube's wear.
constexpr unsigned long kStatusMs = 500;
// How long a note stays in the status bar.
constexpr auto kMessageTime = std::chrono::seconds(5);

constexpr double kZoomLevels[] = {1.0, 1.5, 2.0};

// --- Waking the UI thread -----------------------------------------------------
//
// Xt is not thread-safe: the emulation thread (a new picture), the
// sessions' I/O threads (a trust request) and any thread calling set_title
// write one byte to a pipe XtAppAddInput watches.

class Waker {
public:
    Waker() {
        if (pipe(fd_) != 0) {
            fd_[0] = fd_[1] = -1;
            return;
        }
        for (int fd : fd_) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
    }
    ~Waker() {
        for (int fd : fd_)
            if (fd >= 0) close(fd);
    }
    int read_fd() const { return fd_[0]; }
    // Any thread. One byte in the pipe at a time.
    void wake() {
        if (fd_[1] < 0 || pending_.exchange(true)) return;
        const char b = 1;
        (void)!write(fd_[1], &b, 1);
    }
    // UI thread.
    void drain() {
        char buf[64];
        while (read(fd_[0], buf, sizeof buf) > 0) {
        }
        pending_.store(false);
    }

private:
    int fd_[2] = {-1, -1};
    std::atomic<bool> pending_{false};
};

// --- TLS trust requests: I/O threads wait, the UI thread answers ------------
// (as em34xx-qt's TrustQueue, docs/frontend-qt.md "Dialogs").

class TrustQueue {
public:
    struct Pending {
        telnet::TlsTrustRequest req;
        bool done = false;
        bool abandoned = false;   // ask() returned without this answer
        telnet::TlsTrustDecision decision = telnet::TlsTrustDecision::Reject;
    };

    // `notify`: any thread; makes the UI thread look at the queue.
    void attach(std::function<void()> notify) {
        std::lock_guard<std::mutex> g(mu_);
        notify_ = std::move(notify);
    }

    // On a session's I/O thread.
    telnet::TlsTrustDecision ask(const telnet::TlsTrustRequest& req) {
        std::unique_lock<std::mutex> lock(mu_);
        if (closed_ || draining_ || !notify_) return telnet::TlsTrustDecision::Reject;
        auto p = std::make_shared<Pending>();
        p->req = req;
        queue_.push_back(p);
        notify_();
        // The server may drop an idle handshake; ten minutes is plenty.
        cv_.wait_for(lock, std::chrono::minutes(10), [&] { return p->done || closed_; });
        if (!p->done) {
            p->abandoned = true;
            queue_.erase(std::remove(queue_.begin(), queue_.end(), p), queue_.end());
            return telnet::TlsTrustDecision::Reject;
        }
        return p->decision;
    }

    bool empty() {
        std::lock_guard<std::mutex> g(mu_);
        return queue_.empty();
    }

    std::shared_ptr<Pending> take() {
        std::lock_guard<std::mutex> g(mu_);
        if (queue_.empty()) return nullptr;
        auto p = queue_.front();
        queue_.pop_front();
        return p;
    }

    bool answer(const std::shared_ptr<Pending>& p, telnet::TlsTrustDecision d) {
        std::lock_guard<std::mutex> g(mu_);
        if (p->abandoned) return false;
        p->decision = d;
        p->done = true;
        cv_.notify_all();
        return true;
    }

    void begin_drain() {
        std::lock_guard<std::mutex> g(mu_);
        ++draining_;
        for (auto& p : queue_) p->done = true;
        queue_.clear();
        cv_.notify_all();
    }
    void end_drain() {
        std::lock_guard<std::mutex> g(mu_);
        if (draining_ > 0) --draining_;
    }

    void close() {
        std::lock_guard<std::mutex> g(mu_);
        closed_ = true;
        notify_ = nullptr;
        for (auto& p : queue_) p->done = true;
        queue_.clear();
        cv_.notify_all();
    }

private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Pending>> queue_;
    std::function<void()> notify_;
    bool closed_ = false;
    int draining_ = 0;
};

// Around a teardown of sessions (disconnect, machine rebuild).
class TrustDrain {
public:
    explicit TrustDrain(TrustQueue& q) : q_(q) { q_.begin_drain(); }
    ~TrustDrain() { q_.end_drain(); }
    TrustDrain(const TrustDrain&) = delete;
    TrustDrain& operator=(const TrustDrain&) = delete;

private:
    TrustQueue& q_;
};

// The profile the window is connected with (or last was).
struct CurrentProfile {
    bool active = false;
    Profile p;
    std::string name;   // file stem; "" when untitled
    std::string path;
    bool untitled = false;
    bool modified = false;
    bool accepted_once = false;   // a certificate was accepted for this connection only
    bool overridden[Profile::kMaxSessions] = {};
};

const char kUntitled[] = "Untitled Profile";

struct SessionIndicator {
    const char* orb = "orb-grey";
    const char* lock = "lock-open-dim";
    std::string tip;
    bool operator==(const SessionIndicator& o) const {
        return std::string(orb) == o.orb && std::string(lock) == o.lock && tip == o.tip;
    }
    bool operator!=(const SessionIndicator& o) const { return !(*this == o); }
};

std::string foreign_profile_question(const std::string& path, const Profile& p) {
    std::string text = "This profile is not in your profiles folder:\n\n" + printable(path) +
                       "\n\nOpening it connects to:\n\n";
    for (size_t i = 0; i < p.sessions.size(); ++i) {
        const ProfileSession& ps = p.sessions[i];
        if (!ps.used()) continue;
        text += format("Session %u: %s:%u - ", unsigned(i + 1), printable(ps.host).c_str(), unsigned(ps.port));
        const std::string pin = !ps.cert_sha256.empty()                      ? ps.cert_sha256
                                : p.tls_mode == ProfileTlsMode::Fingerprint ? p.tls_cert_sha256
                                                                            : std::string();
        if (!ps.tls) text += "TLS off (plain telnet, not encrypted)";
        else if (p.tls_mode == ProfileTlsMode::AcceptAll) text += "TLS, certificate NOT VERIFIED";
        else if (!pin.empty()) text += "TLS, only the certificate with SHA-256 " + printable(pin);
        else text += "TLS, verified";
        text += "\n";
    }
    text += "\nA profile from someone else can connect you to a system that imitates your sign-on screen, and "
            "it carries its own certificate settings. Connect only when you know where this file comes from "
            "and recognise these systems.\n\nConnect?";
    return text;
}

std::string file_stem(const std::string& path) { return std::filesystem::path(path).stem().string(); }

// --- SIGINT and SIGTERM ------------------------------------------------------
//
// Ctrl+C in the terminal em34xx-motif was started from, or kill: leave
// through the normal exit path, which saves the battery-backed RAM. The
// handler only sets a flag; the housekeeping timer acts on it.

volatile std::sig_atomic_t g_signal = 0;

extern "C" void motif_frontend_signal(int sig) { g_signal = sig; }

class SignalScope {
public:
    SignalScope() {
        struct sigaction sa = {};
        sa.sa_handler = motif_frontend_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        ::sigaction(SIGINT, &sa, &old_int_);
        ::sigaction(SIGTERM, &sa, &old_term_);
    }
    ~SignalScope() {
        ::sigaction(SIGINT, &old_int_, nullptr);
        ::sigaction(SIGTERM, &old_term_, nullptr);
    }

private:
    struct sigaction old_int_ = {};
    struct sigaction old_term_ = {};
};

// --- The X server gone -------------------------------------------------------
//
// Xlib calls this and then exits the process, so the run() that would have
// returned and let Application finish never does. Stop the emulator and
// write battery-backed RAM (and the tube's wear) here instead.
Application* g_app_for_io_error = nullptr;
std::function<void()> g_io_error_save;

int on_x_io_error(Display* dpy) {
    LOG_ERROR("video", "lost the connection to the X display %s", dpy ? DisplayString(dpy) : "");
    if (g_io_error_save) {
        auto save = std::move(g_io_error_save);
        g_io_error_save = nullptr;
        save();
    }
    if (Application* app = g_app_for_io_error) {
        g_app_for_io_error = nullptr;
        app->finish();
        std::string error;
        app->flush_persistent_state(error);   // logs its own errors
    }
    return 0;   // Xlib exits with status 1
}

// ---------------------------------------------------------------------------
// The main window

class MainWindow {
public:
    MainWindow(Application& app, MotifLaunch& launch, const FrontendOptions& opts, std::atomic<bool>& quit,
               Waker& waker);
    ~MainWindow();

    void set_texts(const std::string& title, const std::string& note) {
        title_ = title;
        note_ = note;
        update_title();
    }
    // Once the window is up: the profile from the command line, the startup
    // profile, or the profile manager.
    void startup();
    // The pipe: a new picture, a trust request, new texts.
    void woken();
    bool done() const { return done_; }
    // Asked to end without questions (the emulator quit, a signal).
    void quit_now();

private:
    struct Item {
        Widget w = nullptr;
    };
    Widget menu(Widget bar, const char* name, const char* label);
    Widget item(Widget menu, const char* label, char mnemonic, std::function<void()> fn,
                const char* accel_text = nullptr, KeySym accel = NoSymbol);
    Widget radio(Widget menu, const char* label, char mnemonic, std::function<void()> fn);
    void run_command(const std::function<void()>& fn);
    void build_menus(Widget bar);
    void build_toolbar(Widget parent);
    void build_status_bar(Widget parent);
    void build_context_menu();
    void apply_zoom();
    void restore_placement();
    void save_placement();
    void save_settings_file();
    void show_message(const std::string& text);

    void terminal_key(const char* function);
    void update_title();
    void update_status();
    void follow_tray();
    void update_ui_state();
    std::string profile_display_name() const;
    unsigned session_count() const;
    SessionIndicator session_indicator(unsigned session, const std::vector<TwinaxSessionStatus>& all) const;
    std::string tls_state_text(const TwinaxSessionStatus* s) const;

    bool apply_terminal_settings(const Profile& p);
    const Model* profile_model(const Profile& p, const std::string& what);
    enum class ModelSwitch { Same, Switched, Failed };
    ModelSwitch switch_model(const Profile& p);
    std::string pointing_device();
    void connect_profile(const Profile& p, bool power_cycle = true);
    bool connected() const { return app_.host_link().bridging(); }
    void new_connection();
    void edit_connection();
    void open_profile_file(const std::string& path, bool confirm_foreign = false);
    void connect_to_profile();
    bool save_current(bool save_as);
    bool confirm_discard();
    void edit_keymap();
    void edit_settings();
    void handle_trust_requests();
    void disconnect();
    void show_tray();
    void toggle_connection();
    void reboot();
    void close_window();   // File > Exit, the window manager's close box

    void burn_tick();
    void set_burn_speed(BurnSpeed speed);
    void replace_tube();
    void save_tube_file();

    void housekeeping();
    void status_tick();
    static void on_wm_close(Widget, XtPointer, XtPointer);
    static void on_session_save(Widget, XtPointer, XtPointer);
    static void on_session_die(Widget, XtPointer, XtPointer);

    Application& app_;
    Emulator& emu_;
    MotifLaunch& launch_;
    std::atomic<bool>& quit_;
    Waker& waker_;
    AppSettings& settings() { return launch_.settings; }
    const UserDirs& dirs() const { return *launch_.dirs; }

    Widget shell_ = nullptr, main_ = nullptr;
    std::unique_ptr<Screen> screen_;
    std::string model_name_;
    std::string title_, note_;
    std::string geometry_;   // the shell's XmNgeometry, kept alive
    bool quitting_ = false;
    bool done_ = false;

    Widget save_item_ = nullptr, save_as_item_ = nullptr, disconnect_item_ = nullptr;
    Widget zoom_in_ = nullptr, zoom_out_ = nullptr;
    std::vector<std::pair<double, Widget>> zoom_items_;
    std::vector<Widget> burn_items_;
    std::map<KeySym, std::function<void()>> accelerators_;
    Widget context_menu_ = nullptr;

    Widget tb_save_ = nullptr, tb_disconnect_ = nullptr;
    std::vector<std::pair<Widget, const char*>> tb_glyphs_;   // toolbar buttons and their glyphs

    Widget profile_label_ = nullptr;
    Widget tray_button_ = nullptr;
    Widget session_box_[Profile::kMaxSessions] = {};
    Widget orb_[Profile::kMaxSessions] = {};
    Widget lock_[Profile::kMaxSessions] = {};
    SessionIndicator indicators_[Profile::kMaxSessions];
    std::string last_profile_text_;
    std::string last_tray_text_ = "\x01";
    bool shown_connected_ = true;
    bool first_status_ = true;
    unsigned shown_sessions_ = 0;
    std::string message_;
    steady::time_point message_until_{};

    TubeWear tube_;
    steady::time_point tube_exposed_ = steady::now();
    steady::time_point tube_saved_ = steady::now();

    std::shared_ptr<TrustQueue> trust_ = std::make_shared<TrustQueue>();
    bool showing_trust_ = false;
    unsigned trust_station_ = 0;
    bool trust_invalid_ = false;
    CurrentProfile cur_;

    XtIntervalId housekeeping_timer_ = 0, status_timer_ = 0;
    bool signal_seen_ = false;
};

MainWindow::MainWindow(Application& app, MotifLaunch& launch, const FrontendOptions& opts, std::atomic<bool>& quit,
                       Waker& waker)
    : app_(app), emu_(app.emulator()), launch_(launch), quit_(quit), waker_(waker) {
    model_name_ = app.model().info().name;
    {
        std::string tube_error;
        if (!load_tube(dirs().tube_file(), tube_, tube_error))
            LOG_WARN("ui", "%s: %s; starting with a new tube", dirs().tube_file().c_str(), tube_error.c_str());
    }
    Display* dpy = ui().dpy;
    // A session shell: X session management saves the terminal's state when
    // the desktop session ends.
    shell_ = XtVaAppCreateShell("em34xx-motif", "Em34xx", sessionShellWidgetClass, dpy, XmNdeleteResponse,
                                XmDO_NOTHING, XmNallowShellResize, True, XmNtitle, "em34xx", XmNiconName, "em34xx",
                                NULL);
    ui().main_shell = shell_;
    const Atom wm_delete = XmInternAtom(dpy, const_cast<char*>("WM_DELETE_WINDOW"), False);
    XmAddWMProtocolCallback(shell_, wm_delete, on_wm_close, this);
    XtAddCallback(shell_, XtNsaveCallback, on_session_save, this);
    XtAddCallback(shell_, XtNdieCallback, on_session_die, this);

    main_ = XmCreateMainWindow(shell_, const_cast<char*>("main"), nullptr, 0);
    XtManageChild(main_);
    Widget bar = XmCreateMenuBar(main_, const_cast<char*>("menubar"), nullptr, 0);
    // No F10 to the menu bar: the keyboard belongs to the terminal.
    XtVaSetValues(bar, XmNmenuAccelerator, "", NULL);
    XtManageChild(bar);

    screen_ = std::make_unique<Screen>(main_, emu_, opts.crt);
    screen_->set_tube(settings().burn_in == BurnSpeed::Off ? nullptr : &tube_);
    screen_->accelerator = [this](KeySym ks) {
        auto it = accelerators_.find(ks);
        if (it == accelerators_.end()) return false;
        run_command(it->second);
        return true;
    };
    screen_->message = [this](const std::string& text) { show_message(text); };
    screen_->context_menu = [this](XButtonEvent* e) {
        XmMenuPosition(context_menu_, e);
        XtManageChild(context_menu_);
    };

    build_menus(bar);
    Widget command = XtVaCreateWidget("toolbar", xmRowColumnWidgetClass, main_, XmNorientation, XmHORIZONTAL,
                                      XmNpacking, XmPACK_TIGHT, XmNspacing, 2, XmNmarginHeight, 2, XmNmarginWidth, 4,
                                      XmNentryVerticalAlignment, XmALIGNMENT_CENTER, NULL);
    build_toolbar(command);
    XtManageChild(command);
    Widget status = XtVaCreateWidget("statusBar", xmFormWidgetClass, main_, XmNmarginWidth, 4, XmNmarginHeight, 2,
                                     NULL);
    build_status_bar(status);
    XtManageChild(status);
    XmMainWindowSetAreas(main_, bar, command, nullptr, nullptr, screen_->widget());
    XtVaSetValues(main_, XmNmessageWindow, status, NULL);
    build_context_menu();

    // --- Picture and trust requests wake the UI thread through the pipe ---
    emu_.set_display_callback([&w = waker_](uint64_t) { w.wake(); });
    trust_->attach([&w = waker_] { w.wake(); });
    {
        auto q = trust_;
        app_.host_link().set_tls_trust_handler([q](const telnet::TlsTrustRequest& r) { return q->ask(r); });
    }

    restore_placement();
    XtRealizeWidget(shell_);
    follow_tray();   // the unsaved session's tray until a profile opens
    update_ui_state();
    screen_->focus();

    g_app_for_io_error = &app_;
    g_io_error_save = [this] { save_tube_file(); };

    housekeeping_timer_ = after(kHousekeepingMs, [this] { housekeeping(); });
    status_timer_ = after(kStatusMs, [this] { status_tick(); });
}

MainWindow::~MainWindow() {
    g_io_error_save = nullptr;
    g_app_for_io_error = nullptr;
    emu_.set_display_callback(nullptr);
    trust_->close();
    app_.host_link().set_tls_trust_handler(nullptr);
    if (housekeeping_timer_) XtRemoveTimeOut(housekeeping_timer_);
    if (status_timer_) XtRemoveTimeOut(status_timer_);
    close_output_tray();
    screen_.reset();
    ui().main_shell = nullptr;
    XtDestroyWidget(shell_);
    // Destroying is deferred to the next dispatch: let it happen.
    while (XtAppPending(ui().app) & (XtIMXEvent | XtIMTimer)) XtAppProcessEvent(ui().app, XtIMXEvent | XtIMTimer);
}

// --- menus ----------------------------------------------------------------------

Widget MainWindow::menu(Widget bar, const char* name, const char* label) {
    Widget pulldown = XmCreatePulldownMenu(bar, const_cast<char*>(name), nullptr, 0);
    XmStr l(label);
    // No mnemonic on the bar: Motif grabs Alt+letter on the shell for them,
    // and every key belongs to the terminal.
    XtVaCreateManagedWidget(name, xmCascadeButtonWidgetClass, bar, XmNlabelString, (XmString)l, XmNsubMenuId, pulldown,
                            NULL);
    return pulldown;
}

// Menu commands run with the keys released, guarded, and hand the keyboard
// back to the screen.
void MainWindow::run_command(const std::function<void()>& fn) {
    screen_->release_keys();
    guarded(shell_, fn);
    if (!done_) screen_->focus();
}

Widget MainWindow::item(Widget m, const char* label, char mnemonic, std::function<void()> fn, const char* accel_text,
                        KeySym accel) {
    XmStr l(label);
    Widget b = XtVaCreateManagedWidget("item", xmPushButtonWidgetClass, m, XmNlabelString, (XmString)l, NULL);
    if (mnemonic) XtVaSetValues(b, XmNmnemonic, KeySym(mnemonic), NULL);
    if (accel_text) {
        XmStr a(accel_text);
        XtVaSetValues(b, XmNacceleratorText, (XmString)a, NULL);
    }
    auto shared = std::make_shared<std::function<void()>>(std::move(fn));
    on(b, XmNactivateCallback, [this, shared] { run_command(*shared); });
    if (accel != NoSymbol) {
        accelerators_[accel] = [b, shared] {
            if (XtIsSensitive(b)) (*shared)();
        };
    }
    return b;
}

Widget MainWindow::radio(Widget m, const char* label, char mnemonic, std::function<void()> fn) {
    XmStr l(label);
    Widget t = XtVaCreateManagedWidget("radio", xmToggleButtonWidgetClass, m, XmNlabelString, (XmString)l,
                                       XmNindicatorType, XmONE_OF_MANY_ROUND, XmNvisibleWhenOff, True, NULL);
    if (mnemonic) XtVaSetValues(t, XmNmnemonic, KeySym(mnemonic), NULL);
    auto shared = std::make_shared<std::function<void()>>(std::move(fn));
    on(t, XmNvalueChangedCallback, [this, t, shared] {
        if (XmToggleButtonGetState(t)) run_command(*shared);
    });
    return t;
}

// Accelerators use Ctrl+Shift only; every other key belongs to the terminal.
void MainWindow::build_menus(Widget bar) {
    Widget file = menu(bar, "file", "File");
    item(file, "New Connection...", 'N', [this] { new_connection(); }, "Ctrl+Shift+N", XK_n);
    item(file, "Connect to Profile...", 'C', [this] { connect_to_profile(); }, "Ctrl+Shift+O", XK_o);
    separator(file);
    save_item_ = item(file, "Save", 'S', [this] { save_current(false); }, "Ctrl+Shift+S", XK_s);
    save_as_item_ = item(file, "Save As...", 'A', [this] { save_current(true); });
    separator(file);
    disconnect_item_ = item(file, "Disconnect", 'D', [this] { toggle_connection(); }, "Ctrl+Shift+D", XK_d);
    separator(file);
    item(file, "Exit", 'x', [this] { close_window(); });

    Widget edit = menu(bar, "edit", "Edit");
    item(edit, "Copy", 'C', [this] {
        if (!screen_->copy_text()) show_message("Screen text is unavailable.");
    }, "Ctrl+Shift+C", XK_c);
    item(edit, "Copy Screen", 'S', [this] {
        if (!screen_->copy_text(true)) show_message("Screen text is unavailable.");
    });
    item(edit, "Copy Screen as Image", 'I', [this] {
        if (!screen_->copy_image()) show_message("There is no screen picture to copy.");
    });
    item(edit, "Select All", 'A', [this] {
        if (!screen_->select_all_text()) show_message("Screen text is unavailable.");
    }, "Ctrl+Shift+A", XK_a);
    item(edit, "Paste", 'P', [this] { screen_->paste(); }, "Ctrl+Shift+V", XK_v);
    separator(edit);
    item(edit, "Connection Settings...", 'C', [this] { edit_connection(); }, "Ctrl+Shift+E", XK_e);
    item(edit, "Keymap...", 'K', [this] { edit_keymap(); });
    item(edit, "Settings...", 'e', [this] { edit_settings(); });

    Widget view = menu(bar, "view", "View");
    Widget zoom = XmCreatePulldownMenu(view, const_cast<char*>("zoom"), nullptr, 0);
    XtVaSetValues(zoom, XmNradioBehavior, True, NULL);
    {
        XmStr l("Zoom");
        XtVaCreateManagedWidget("zoomCascade", xmCascadeButtonWidgetClass, view, XmNlabelString, (XmString)l,
                                XmNsubMenuId, zoom, XmNmnemonic, XK_Z, NULL);
    }
    struct Level {
        const char* text;
        char mnemonic;
        double factor;
    };
    for (const Level& l : {Level{"1x", '1', 1.0}, Level{"1.5x", '.', 1.5}, Level{"2x", '2', 2.0}}) {
        Widget z = radio(zoom, l.text, l.mnemonic, [this, f = l.factor] {
            settings().zoom = f;
            apply_zoom();
            save_settings_file();
        });
        zoom_items_.emplace_back(l.factor, z);
    }
    separator(zoom);
    auto step = [this](bool in) {
        double z = settings().zoom;
        for (double level : kZoomLevels) {
            if (in && level > settings().zoom + 0.01) {
                z = level;
                break;
            }
            if (!in && level < settings().zoom - 0.01) z = level;
        }
        settings().zoom = z;
        apply_zoom();
        save_settings_file();
    };
    zoom_in_ = item(zoom, "Zoom In", 'I', [step] { step(true); });
    zoom_out_ = item(zoom, "Zoom Out", 'O', [step] { step(false); });
    separator(view);
    item(view, "Output Tray...", 'T', [this] { show_tray(); }, "Ctrl+Shift+T", XK_t);
    separator(view);
    Widget burn = XmCreatePulldownMenu(view, const_cast<char*>("burn"), nullptr, 0);
    XtVaSetValues(burn, XmNradioBehavior, True, NULL);
    {
        XmStr l("Burn-in");
        XtVaCreateManagedWidget("burnCascade", xmCascadeButtonWidgetClass, view, XmNlabelString, (XmString)l,
                                XmNsubMenuId, burn, XmNmnemonic, XK_B, NULL);
    }
    int speed = 0;
    for (const char* label : {"Off", "Slow", "Fast", "Hyper"}) {
        burn_items_.push_back(radio(burn, label, label[0], [this, speed] { set_burn_speed(BurnSpeed(speed)); }));
        ++speed;
    }
    separator(burn);
    item(burn, "Replace CRT...", 'R', [this] { replace_tube(); });
    // Radio items and enabled states follow the settings when the menu opens.
    on(view, XmNmapCallback, [this] {
        const double z = settings().zoom;
        const double shown = z >= 2.0 ? 2.0 : z >= 1.5 ? 1.5 : 1.0;
        for (auto& [factor, w] : zoom_items_) XmToggleButtonSetState(w, factor == shown, False);
        set_sensitive(zoom_in_, z < 2.0);
        set_sensitive(zoom_out_, z > 1.0);
        for (size_t i = 0; i < burn_items_.size(); ++i)
            XmToggleButtonSetState(burn_items_[i], i == size_t(settings().burn_in), False);
    });

    Widget terminal = menu(bar, "terminal", "Terminal");
    item(terminal, "Attn", 'A', [this] { terminal_key("attn"); });
    item(terminal, "SysRq", 'S', [this] { terminal_key("sysrq"); });
    item(terminal, "Reset", 'R', [this] { terminal_key("reset"); });
    item(terminal, "Setup", 'u', [this] { terminal_key("setup"); });
    separator(terminal);
    item(terminal, "Reboot (Power Cycle)", 'b', [this] { reboot(); });

    Widget help = menu(bar, "help", "Help");
    item(help, "Show Log File", 'L', [this] { open_with_desktop(shell_, dirs().root() + "/em34xx-motif.log"); });
    item(help, "Open User Folder", 'F', [this] { open_with_desktop(shell_, dirs().root()); });
    separator(help);
    item(help, "About...", 'A', [this] { about_dialog(shell_, dirs()); });
    // Motif puts the Help menu at the right end of the bar.
    WidgetList kids = nullptr;
    Cardinal count = 0;
    XtVaGetValues(bar, XmNchildren, &kids, XmNnumChildren, &count, NULL);
    if (count) XtVaSetValues(bar, XmNmenuHelpWidget, kids[count - 1], NULL);

    on(file, XmNmapCallback, [this] { update_status(); });
}

// A right click on the screen: Copy, Paste, Copy Screen, Copy Screen as
// Image, Select All.
void MainWindow::build_context_menu() {
    context_menu_ = XmCreatePopupMenu(screen_->widget(), const_cast<char*>("screenMenu"), nullptr, 0);
    // The popup is posted by the screen (Screen::context_menu), not by
    // Motif's own button binding, which the terminal's mouse may own.
    XtVaSetValues(context_menu_, XmNpopupEnabled, XmPOPUP_DISABLED, NULL);
    item(context_menu_, "Copy", 'C', [this] {
        if (!screen_->copy_text()) show_message("Screen text is unavailable.");
    }, "Ctrl+Shift+C");
    item(context_menu_, "Paste", 'P', [this] { screen_->paste(); }, "Ctrl+Shift+V");
    separator(context_menu_);
    item(context_menu_, "Copy Screen", 'S', [this] {
        if (!screen_->copy_text(true)) show_message("Screen text is unavailable.");
    });
    item(context_menu_, "Copy Screen as Image", 'I', [this] {
        if (!screen_->copy_image()) show_message("There is no screen picture to copy.");
    });
    item(context_menu_, "Select All", 'A', [this] {
        if (!screen_->select_all_text()) show_message("Screen text is unavailable.");
    }, "Ctrl+Shift+A");
}

void MainWindow::build_toolbar(Widget bar) {
    auto tool = [this, bar](const char* glyph_name, const char* tip, std::function<void()> fn) {
        Widget b = XtVaCreateManagedWidget("tool", xmPushButtonWidgetClass, bar, XmNlabelType, XmPIXMAP,
                                           XmNmarginWidth, 2, XmNmarginHeight, 2, NULL);
        no_traversal(b);
        set_tooltip(b, tip);
        auto shared = std::make_shared<std::function<void()>>(std::move(fn));
        on(b, XmNactivateCallback, [this, shared] { run_command(*shared); });
        tb_glyphs_.emplace_back(b, glyph_name);
        return b;
    };
    auto gap = [bar] {
        XtVaCreateManagedWidget("gap", xmSeparatorWidgetClass, bar, XmNorientation, XmVERTICAL, XmNheight, 20,
                                XmNmargin, 2, NULL);
    };
    tool("new-connection", "New Connection", [this] { new_connection(); });
    tool("profiles", "Connect to Profile", [this] { connect_to_profile(); });
    tb_save_ = tool("save", "Save Profile", [this] { save_current(false); });
    gap();
    tb_disconnect_ = tool("disconnect", "Disconnect", [this] { toggle_connection(); });
    tool("reboot", "Reboot (Power Cycle)", [this] { reboot(); });
    gap();
    tool("settings", "Settings", [this] { edit_settings(); });
    tool("keymap", "Keymap", [this] { edit_keymap(); });
    gap();
    // Attn, SysRq, Reset and Setup show their names.
    for (const char* name : {"Attn", "SysRq", "Reset", "Setup"}) {
        std::string fn_name = name;
        for (char& c : fn_name) c = char(std::tolower((unsigned char)c));
        Widget b = button(bar, name, nullptr, "toolText");
        no_traversal(b);
        on(b, XmNactivateCallback, [this, fn_name] { run_command([this, fn_name] { terminal_key(fn_name.c_str()); }); });
    }
    // Glyphs need the buttons' background: set once they exist.
    for (auto& [w, name] : tb_glyphs_) {
        if (Pixmap pm = glyph(name, 24, w)) XtVaSetValues(w, XmNlabelPixmap, pm, NULL);
    }
}

// Status bar: the profile (or a note) on the left; on the right "N new
// printouts" and, per session, an orb (its state) and a lock (TLS), each
// with the session's tooltip.
void MainWindow::build_status_bar(Widget form) {
    Widget right = XtVaCreateManagedWidget("sessions", xmRowColumnWidgetClass, form, XmNorientation, XmHORIZONTAL,
                                           XmNpacking, XmPACK_TIGHT, XmNspacing, 6, XmNmarginWidth, 0,
                                           XmNmarginHeight, 0, XmNentryVerticalAlignment, XmALIGNMENT_CENTER,
                                           XmNrightAttachment, XmATTACH_FORM, XmNtopAttachment, XmATTACH_FORM,
                                           XmNbottomAttachment, XmATTACH_FORM, NULL);
    tray_button_ = button(right, " ", nullptr, "trayButton");
    XtVaSetValues(tray_button_, XmNshadowThickness, 0, NULL);
    no_traversal(tray_button_);
    set_tooltip(tray_button_, "Open the output tray");
    on(tray_button_, XmNactivateCallback, [this] { run_command([this] { show_tray(); }); });
    XtUnmanageChild(tray_button_);
    for (unsigned i = 0; i < Profile::kMaxSessions; ++i) {
        session_box_[i] = hbox(right, "session", 2);
        orb_[i] = XtVaCreateManagedWidget("orb", xmLabelWidgetClass, session_box_[i], XmNlabelType, XmPIXMAP, NULL);
        lock_[i] = XtVaCreateManagedWidget("lock", xmLabelWidgetClass, session_box_[i], XmNlabelType, XmPIXMAP, NULL);
        XtUnmanageChild(session_box_[i]);
    }
    profile_label_ = XtVaCreateManagedWidget("profile", xmLabelWidgetClass, form, XmNalignment, XmALIGNMENT_BEGINNING,
                                             XmNleftAttachment, XmATTACH_FORM, XmNtopAttachment, XmATTACH_FORM,
                                             XmNbottomAttachment, XmATTACH_FORM, XmNrightAttachment, XmATTACH_WIDGET,
                                             XmNrightWidget, right, XmNrecomputeSize, False, NULL);
    set_label(profile_label_, "No profile");
}

void MainWindow::show_message(const std::string& text) {
    message_ = text;
    message_until_ = steady::now() + kMessageTime;
    update_status();
}

unsigned MainWindow::session_count() const {
    const size_t n = cur_.active ? cur_.p.session_slots() : app_.model().info().sessions.size();
    return unsigned(std::min<size_t>(std::max<size_t>(n, 1), Profile::kMaxSessions));
}

// The picture area becomes the presented frame times the zoom, shrunk to
// fit the screen; resizing by hand stays possible and choosing a zoom
// snaps back.
void MainWindow::apply_zoom() {
    int w = int(screen_->presented_width() * settings().zoom);
    int h = int(screen_->presented_height() * settings().zoom);
    Display* dpy = ui().dpy;
    const int scr = DefaultScreen(dpy);
    // Room for the frame, the bars and a panel.
    const int avail_w = DisplayWidth(dpy, scr) - 40, avail_h = DisplayHeight(dpy, scr) - 160;
    if (w > avail_w || h > avail_h) {
        const double f = std::min(double(avail_w) / w, double(avail_h) / h);
        w = int(w * f);
        h = int(h * f);
    }
    screen_->set_size(w, h);
}

void MainWindow::restore_placement() {
    const WindowPlacement& wp = settings().window;
    Display* dpy = ui().dpy;
    const int scr = DefaultScreen(dpy);
    const int sw = DisplayWidth(dpy, scr), sh = DisplayHeight(dpy, scr);
    if (wp.valid && wp.width > 0 && wp.height > 0 && wp.width <= sw && wp.height <= sh) {
        const int x = std::max(0, std::min(wp.x, sw - wp.width));
        const int y = std::max(0, std::min(wp.y, sh - wp.height));
        // The size is the window without its frame; the position is the
        // frame's (USPosition: the window manager places it there).
        geometry_ = format("%dx%d+%d+%d", wp.width, wp.height, x, y);
        XtVaSetValues(shell_, XmNgeometry, geometry_.c_str(), NULL);
        return;
    }
    apply_zoom();
}

void MainWindow::save_placement() {
    if (!shell_ || !XtIsRealized(shell_)) return;
    Display* dpy = XtDisplay(shell_);
    Window win = XtWindow(shell_);
    XWindowAttributes attr;
    if (!XGetWindowAttributes(dpy, win, &attr) || attr.width <= 0 || attr.height <= 0) return;
    // The window manager's frame: the ancestor that is a child of the root.
    Window root = 0, parent = 0, *kids = nullptr;
    unsigned n = 0;
    Window frame = win;
    for (Window w = win;;) {
        if (!XQueryTree(dpy, w, &root, &parent, &kids, &n)) break;
        if (kids) XFree(kids);
        if (parent == root || parent == 0) {
            frame = w;
            break;
        }
        w = parent;
    }
    XWindowAttributes fattr;
    int x = 0, y = 0;
    if (frame != win && XGetWindowAttributes(dpy, frame, &fattr)) {
        x = fattr.x;
        y = fattr.y;
    } else {
        Window child = 0;
        XTranslateCoordinates(dpy, win, attr.root, 0, 0, &x, &y, &child);
    }
    WindowPlacement& s = settings().window;
    s.valid = true;
    s.x = x;
    s.y = y;
    s.width = attr.width;
    s.height = attr.height;
    s.maximized = false;
}

void MainWindow::save_settings_file() {
    save_placement();
    std::string error;
    if (!save_settings(dirs().settings_file(), settings(), error)) LOG_WARN("ui", "%s", error.c_str());
}

// Press and release one of the terminal's own keys through the keyboard
// model.
void MainWindow::terminal_key(const char* function) {
    const bool ok = emu_.with_machine([&](Machine& m) {
        if (!m.terminal_key(function, true)) return false;
        m.terminal_key(function, false);
        return true;
    });
    if (!ok) LOG_WARN("input", "this keyboard has no %s key", function);
}

// ---------------------------------------------------------------------------
// Title and status

std::string MainWindow::profile_display_name() const {
    if (!cur_.active) return std::string();
    return (cur_.untitled ? std::string(kUntitled) : cur_.name) + (cur_.modified ? "*" : "");
}

void MainWindow::update_title() {
    std::string t;
    const std::string prof = profile_display_name();
    if (!prof.empty()) t = prof + " - ";
    t += title_.empty() ? "IBM " + app_.variant().id + " - em34xx" : title_;
    if (!note_.empty()) t += " - " + note_;
    XtVaSetValues(shell_, XmNtitle, t.c_str(), XmNiconName, t.c_str(), NULL);
}

std::string MainWindow::tls_state_text(const TwinaxSessionStatus* s) const {
    if (cur_.p.tls_mode == ProfileTlsMode::AcceptAll) return "TLS, certificate not verified";
    if (!s || !s->connected) return "TLS";
    if (s->address < Profile::kMaxSessions && cur_.overridden[s->address])
        return "TLS, certificate NOT VALID (accepted for this connection)";
    switch (cur_.p.tls_mode) {
    case ProfileTlsMode::System: return cur_.accepted_once ? "TLS, certificate accepted once" : "TLS, verified";
    case ProfileTlsMode::AcceptAll: break;
    case ProfileTlsMode::Fingerprint:
        return cur_.accepted_once ? "TLS, certificate accepted once" : "TLS, trusted certificate";
    }
    return "TLS";
}

SessionIndicator MainWindow::session_indicator(unsigned i, const std::vector<TwinaxSessionStatus>& all) const {
    SessionIndicator ind;
    const std::string label = format("Session %u", i + 1);
    if (!cur_.active || !cur_.p.session(i).used()) {
        ind.tip = label + ": not configured";
        return ind;
    }
    const ProfileSession& ps = cur_.p.session(i);
    const TwinaxSessionStatus* s = nullptr;
    for (const TwinaxSessionStatus& x : all) {
        if (x.address == i) s = &x;
    }
    const bool tls = s ? s->tls : ps.tls;
    ind.lock = !tls ? "lock-open" : cur_.p.tls_mode == ProfileTlsMode::AcceptAll ? "lock-closed-dim" : "lock-closed";
    std::string state;
    if (showing_trust_ && trust_station_ == i) {
        ind.orb = "orb-orange";
        state = trust_invalid_ ? "connecting, the certificate is not valid: waiting for your answer"
                               : "connecting, the certificate is not trusted: waiting for your answer";
    } else if (!s) {
        ind.orb = "orb-red";
        state = "disconnected";
    } else if (s->connected && s->state == "ready") {
        ind.orb = "orb-green";
        state = "connected";
    } else if (s->held || s->state == "closed" || s->state == "failed" || s->state == "disconnected") {
        ind.orb = "orb-red";
        state = s->held ? "disconnected" : s->state == "failed" ? "failed" : "closed";
        if (!s->error.empty()) state += " (" + s->error + ")";
        if (!s->held) state += ", retrying";
    } else {
        ind.orb = "orb-orange";
        state = s->state.empty() ? "connecting" : s->state;
    }
    const std::string peer = s && !s->peer.empty() ? s->peer : format("%s:%u", ps.host.c_str(), unsigned(ps.port));
    ind.tip = label + (s && s->printer ? " (printer)" : "") + ": " + printable(peer) + "\n" + state + "\n" +
              (tls ? tls_state_text(s) : "TLS off (plain telnet)");
    return ind;
}

void MainWindow::follow_tray() {
    const std::string name = cur_.active && !cur_.untitled ? cur_.name : std::string();
    std::string error;
    if (!app_.set_output_tray(output_tray_dir(dirs().root(), name), error))
        LOG_WARN("motif", "output tray: %s", error.c_str());
}

void MainWindow::update_status() {
    const std::vector<TwinaxSessionStatus> sessions = app_.host_link().sessions();
    std::string left = cur_.active ? "Profile: " + profile_display_name() : std::string("No profile");
    if (!message_.empty()) {
        if (steady::now() < message_until_) left = message_;
        else message_.clear();
    }
    if (left != last_profile_text_) {
        set_label(profile_label_, printable(left));
        last_profile_text_ = left;
    }
    {
        const std::shared_ptr<OutputTray> tray = app_.output_tray();
        const std::string note = tray ? tray_status_text(tray->unread_count()) : std::string();
        if (note != last_tray_text_) {
            last_tray_text_ = note;
            if (note.empty()) {
                XtUnmanageChild(tray_button_);
            } else {
                set_label(tray_button_, note);
                XtManageChild(tray_button_);
            }
        }
    }
    const unsigned shown = session_count();
    if (shown != shown_sessions_) {
        for (unsigned i = 0; i < Profile::kMaxSessions; ++i) {
            if (i < shown) XtManageChild(session_box_[i]);
            else XtUnmanageChild(session_box_[i]);
        }
        shown_sessions_ = shown;
    }
    for (unsigned i = 0; i < shown; ++i) {
        const SessionIndicator ind = session_indicator(i, sessions);
        if (!first_status_ && ind == indicators_[i]) continue;
        if (Pixmap pm = glyph(ind.orb, 16, orb_[i])) XtVaSetValues(orb_[i], XmNlabelPixmap, pm, NULL);
        if (Pixmap pm = glyph(ind.lock, 16, lock_[i])) XtVaSetValues(lock_[i], XmNlabelPixmap, pm, NULL);
        set_tooltip(orb_[i], ind.tip);
        set_tooltip(lock_[i], ind.tip);
        indicators_[i] = ind;
    }
    first_status_ = false;
    // Disconnect / Reconnect: one command, its text and picture follow the
    // state.
    const bool on_line = connected();
    if (on_line != shown_connected_) {
        shown_connected_ = on_line;
        set_label(disconnect_item_, on_line ? "Disconnect" : "Reconnect");
        XtVaSetValues(disconnect_item_, XmNmnemonic, on_line ? XK_D : XK_R, NULL);
        if (Pixmap pm = glyph(on_line ? "disconnect" : "reconnect", 24, tb_disconnect_))
            XtVaSetValues(tb_disconnect_, XmNlabelPixmap, pm, NULL);
        set_tooltip(tb_disconnect_, on_line ? "Disconnect" : "Reconnect");
    }
    set_sensitive(disconnect_item_, on_line || cur_.active);
    set_sensitive(tb_disconnect_, on_line || cur_.active);
    set_sensitive(save_item_, cur_.active);
    set_sensitive(save_as_item_, cur_.active);
    set_sensitive(tb_save_, cur_.active);
}

void MainWindow::update_ui_state() {
    update_title();
    update_status();
}

// ---------------------------------------------------------------------------
// Profiles and connections

const Model* MainWindow::profile_model(const Profile& p, const std::string& what) {
    const Model* model = nullptr;
    for (const Model* m : runnable_models())
        if (m->info().name == p.model) model = m;
    if (!model) {
        error_box(shell_, what + " is for the IBM " + p.model + ", which this version of em34xx cannot emulate.");
        return nullptr;
    }
    return ensure_model_roms(shell_, dirs(), *model, what, &model->variant_named(p.variant)) ? model : nullptr;
}

std::string MainWindow::pointing_device() {
    const std::string d = emu_.with_machine([](Machine& m) { return m.options().pointing_device; });
    return d == "none" ? std::string() : d;
}

MainWindow::ModelSwitch MainWindow::switch_model(const Profile& p) {
    Profile want = p;
    want.normalize();
    if (want.model == model_name_ && want.variant == app_.variant().id && want.pointing_device == pointing_device())
        return ModelSwitch::Same;
    const Model* model = profile_model(p, "This connection");
    if (!model) return ModelSwitch::Failed;
    // The new terminal as the profile describes it, with its own
    // battery-backed RAM file (its setup); the keyboard stays.
    TerminalOptions options = emu_.with_machine([](Machine& m) { return m.options(); });
    options.variant = want.variant;
    options.phosphor = want.phosphor;
    options.pointing_device = want.pointing_device.empty() ? "none" : want.pointing_device;
    const std::string stored_as = model->storage_name(model->variant_named(want.variant));
    options.nvram_path = dirs().nvram_file(stored_as);
    options.eeprom_path = dirs().eeprom_file(stored_as);
    std::string error;
    bool ok = false;
    {
        TrustDrain drain(*trust_);   // the rebuild closes the sessions
        screen_->release_keys();
        ok = app_.set_model(*model, options, error);
    }
    if (!ok) {
        error_box(shell_, "Cannot start the IBM " + want.variant + ": " + error);
        return ModelSwitch::Failed;
    }
    model_name_ = model->info().name;
    screen_->redraw();
    update_ui_state();
    return ModelSwitch::Switched;
}

bool MainWindow::apply_terminal_settings(const Profile& p) {
    if (screen_->crt().enabled != p.crt) {
        CrtParams crt = screen_->crt();
        crt.enabled = p.crt;
        app_.set_crt(crt);
        screen_->set_crt(crt);
    }
    Profile want = p;
    want.normalize();
    if (!want.phosphor.empty() && want.variant == app_.variant().id) {
        std::string error;
        if (!app_.set_phosphor(want.phosphor, error)) {
            error_box(shell_, std::string("Cannot change the CRT type: ") + error);
            return false;
        }
    }
    screen_->redraw();
    return true;
}

void MainWindow::connect_profile(const Profile& p, bool power_cycle) {
    const ModelSwitch switched = switch_model(p);
    if (switched == ModelSwitch::Failed) {
        update_ui_state();
        return;
    }
    AppConfig cfg;
    std::string error, message;
    if (!profile_connect_config(p, app_.host_link().base(), settings().tls_min_version, cfg, error)) {
        error_box(shell_, "Cannot connect: " + error);
        return;
    }
    const bool rebuilt = switched == ModelSwitch::Switched;
    {
        TrustDrain drain(*trust_);
        apply_terminal_settings(p);
        screen_->release_keys();
        std::string ignored;
        app_.host_link().disconnect(ignored);   // "not connected" is fine
    }
    cur_.accepted_once = false;
    for (bool& o : cur_.overridden) o = false;
    const bool ok = power_cycle && !rebuilt ? app_.connect_after_power_cycle(cfg, message, error)
                                            : app_.host_link().connect(cfg, message, error);
    if (!ok) {
        error_box(shell_, error);
        update_ui_state();
        return;
    }
    LOG_INFO("tn5250", "%s", trim(message).c_str());
    update_ui_state();
}

void MainWindow::new_connection() {
    Profile p;
    p.model = model_name_;
    p.variant = app_.variant().id;
    p.phosphor = app_.config().terminal.phosphor;
    if (!profile_editor_dialog(shell_, p, ProfileEditMode::Connect, settings(), dirs(), "New Connection")) return;
    if (!profile_model(p, "This connection")) return;
    if (!confirm_discard()) return;
    cur_ = CurrentProfile();
    cur_.active = true;
    cur_.p = p;
    cur_.untitled = true;
    cur_.modified = true;   // never saved
    follow_tray();
    connect_profile(cur_.p);
}

// Edit > Connection Settings: the running profile in the editor. Changes
// mark it modified and apply now (as em34xx-qt's edit_connection).
void MainWindow::edit_connection() {
    if (!cur_.active) {
        new_connection();
        return;
    }
    Profile p = cur_.p;
    const std::string title = "Connection Settings: " + (cur_.untitled ? std::string(kUntitled) : cur_.name);
    if (!profile_editor_dialog(shell_, p, ProfileEditMode::Apply, settings(), dirs(), title)) return;
    if (p == cur_.p) return;
    Profile old = cur_.p;
    old.normalize();
    p.normalize();
    const bool new_type = p.model != model_name_ || p.variant != app_.variant().id;
    const bool new_pointer = p.pointing_device != pointing_device();
    if ((new_type || new_pointer) &&
        (!profile_model(p, "This connection") ||
         !ask_yes_no(shell_, (new_type ? "Change the terminal type to IBM " + p.variant + "?"
                              : p.pointing_device.empty() ? std::string("Unplug the terminal's mouse?")
                                                          : std::string("Plug a mouse into the terminal?")) +
                                 " The terminal restarts and reconnects."))) {
        p.model = old.model;
        p.variant = old.variant;
        p.phosphor = old.phosphor;
        p.pointing_device = old.pointing_device;
        p.normalize();
    }
    Profile same_terminal = old;
    same_terminal.model = p.model;
    same_terminal.variant = p.variant;
    same_terminal.phosphor = p.phosphor;
    same_terminal.crt = p.crt;
    same_terminal.pointing_device = p.pointing_device;
    bool printer_changed = false;
    for (size_t i = 0; i < std::min(same_terminal.sessions.size(), p.sessions.size()); ++i) {
        printer_changed = printer_changed || same_terminal.sessions[i].printer != p.sessions[i].printer;
        same_terminal.sessions[i].printer = p.sessions[i].printer;
    }
    const bool connection_changed = same_terminal != p;
    const bool was_connected = connected();
    const ModelSwitch switched = switch_model(p);
    if (switched == ModelSwitch::Failed) {
        p.model = old.model;
        p.variant = old.variant;
        p.phosphor = old.phosphor;
        p.pointing_device = old.pointing_device;
    }
    if (!apply_terminal_settings(p)) p.phosphor = app_.config().terminal.phosphor;
    const bool rebuilt = switched == ModelSwitch::Switched;
    if (p != old) {
        cur_.p = p;
        cur_.modified = true;
    }
    if (printer_changed) refresh_output_tray();
    if (was_connected && (rebuilt || connection_changed)) connect_profile(cur_.p, false);
    update_ui_state();
}

void MainWindow::show_tray() {
    show_output_tray(shell_, app_, [this](const std::string& source) { return cur_.p.printer_for(source); });
}

void MainWindow::disconnect() {
    {
        TrustDrain drain(*trust_);
        std::string error;
        app_.host_link().disconnect(error);   // "not connected" is fine
    }
    update_ui_state();
}

void MainWindow::toggle_connection() {
    if (connected()) disconnect();
    else if (cur_.active) connect_profile(cur_.p, false);
}

void MainWindow::reboot() { app_.power_on(); }

void MainWindow::open_profile_file(const std::string& path, bool confirm_foreign) {
    Profile p;
    std::string error;
    if (!load_profile(path, p, error)) {
        error_box(shell_, error);
        return;
    }
    if (confirm_foreign && !file_in_folder(path, dirs().profiles()) &&
        !ask_yes_no(shell_, foreign_profile_question(path, p), true, true))
        return;
    if (!profile_model(p, "This profile")) return;
    if (!confirm_discard()) return;
    cur_ = CurrentProfile();
    cur_.active = true;
    cur_.p = p;
    cur_.name = file_stem(path);
    cur_.path = path;
    follow_tray();
    connect_profile(cur_.p);
}

void MainWindow::connect_to_profile() {
    const std::string name = profile_manager_dialog(shell_, dirs(), settings());
    if (!name.empty()) open_profile_file(dirs().profile_path(name));
}

bool MainWindow::save_current(bool save_as) {
    if (!cur_.active) return false;
    if (cur_.untitled || save_as) {
        std::string name = cur_.untitled ? dirs().unique_profile_name(cur_.p.sessions[0].host) : cur_.name;
        if (!name_dialog(shell_, "Save Profile As", "Profile name:", name)) return false;
        if (dirs().profile_exists(name) && (cur_.untitled || name != cur_.name) &&
            !ask_yes_no(shell_, "A profile named \"" + name + "\" exists. Replace it?"))
            return false;
        std::string error;
        if (!save_profile(dirs().profile_path(name), cur_.p, error)) {
            error_box(shell_, error);
            return false;
        }
        const bool was_untitled = cur_.untitled;
        const std::shared_ptr<OutputTray> before = app_.output_tray();
        cur_.name = name;
        cur_.path = dirs().profile_path(name);
        cur_.untitled = false;
        follow_tray();
        // A session saved for the first time takes its printouts along.
        const std::shared_ptr<OutputTray> after = app_.output_tray();
        if (was_untitled && before && after && before != after && !before->move_all_to(*after, error))
            error_box(shell_, error);
    } else {
        std::string error;
        if (!save_profile(cur_.path, cur_.p, error)) {
            error_box(shell_, error);
            return false;
        }
    }
    cur_.modified = false;
    update_ui_state();
    return true;
}

bool MainWindow::confirm_discard() {
    if (!cur_.active || !cur_.modified) return true;
    const std::string name = cur_.untitled ? std::string(kUntitled) : cur_.name;
    switch (ask_save(shell_, "Save the changes to the profile \"" + printable(name) + "\"?")) {
    case SaveChoice::Cancel: return false;
    case SaveChoice::Save: return save_current(false);
    case SaveChoice::Discard: return true;
    }
    return true;
}

void MainWindow::handle_trust_requests() {
    if (showing_trust_) return;   // the loop below picks up later requests
    // Another dialog is up: the prompt waits until it has closed. The status
    // timer comes back here.
    if (trust_->empty() || modal_open() || quitting_) return;
    showing_trust_ = true;
    screen_->release_keys();
    while (auto p = trust_->take()) {
        const std::string name =
            cur_.active ? (cur_.untitled ? std::string(kUntitled) : cur_.name) : std::string("(none)");
        trust_station_ = p->req.station;
        trust_invalid_ = p->req.problem == telnet::TlsTrustProblem::Invalid;
        update_status();
        const telnet::TlsTrustDecision d =
            trust_invalid_ ? (certificate_invalid_dialog(shell_, p->req) ? telnet::TlsTrustDecision::AcceptOnce
                                                                         : telnet::TlsTrustDecision::Reject)
                           : trust_dialog(shell_, p->req, name);
        if (!trust_->answer(p, d)) {
            if (d != telnet::TlsTrustDecision::Reject)
                info_box(shell_, format("No answer in time; the connection to %s:%u was closed.",
                                        printable(p->req.host).c_str(), unsigned(p->req.port)));
        } else if (trust_invalid_) {
            if (p->req.station < Profile::kMaxSessions)
                cur_.overridden[p->req.station] = d == telnet::TlsTrustDecision::AcceptOnce;
        } else {
            if (p->req.station < Profile::kMaxSessions && d != telnet::TlsTrustDecision::Reject)
                cur_.overridden[p->req.station] = false;
            if (d == telnet::TlsTrustDecision::AcceptPermanently && cur_.active) {
                profile_trust_certificate(cur_.p, p->req.station, p->req.peer.sha256);
                std::string error;
                if (!cur_.untitled && save_profile(cur_.path, cur_.p, error)) {
                    cur_.modified = false;
                } else {
                    cur_.modified = true;
                    if (!error.empty()) error_box(shell_, error);
                }
            } else if (d == telnet::TlsTrustDecision::AcceptOnce) {
                cur_.accepted_once = true;
            }
        }
        // Rejected: keep the session closed instead of reconnecting into the
        // same question (after the I/O thread has had its answer).
        if (d == telnet::TlsTrustDecision::Reject) {
            const unsigned station = p->req.station;
            after(0, [this, station] {
                std::string error;
                app_.host_link().disconnect_station(station, error);
                update_status();
            });
        }
        update_ui_state();
        if (quitting()) break;
    }
    showing_trust_ = false;
    update_status();
    screen_->focus();
}

void MainWindow::edit_keymap() {
    KeymapFile file = pcomm_keymap_file();
    std::string text, error;
    std::error_code ec;
    if (std::filesystem::exists(dirs().keymap_file(), ec)) {
        if (!read_text_file(dirs().keymap_file(), text, error) ||
            !parse_keymap_file(text, dirs().keymap_file(), file, error)) {
            error_box(shell_, error + "\n\nThe keymap editor starts from the default (PCOMM) keymap.");
            file = pcomm_keymap_file();
        }
    }
    if (!keymap_dialog(shell_, file)) return;
    if (!write_text_file(dirs().keymap_file(),
                         keymap_file_to_toml(file, "em34xx host keymap (written by em34xx-motif; docs/keyboard.md).\n"
                                                   "Applies to every profile."),
                         error)) {
        error_box(shell_, error);
        return;
    }
    launch_.keymap_path = dirs().keymap_file();
    if (!emu_.with_machine([&](Machine& m) { return m.set_keymap(launch_.keymap_path, error); }))
        error_box(shell_, "The keymap was saved but could not be applied: " + error);
}

void MainWindow::edit_settings() {
    AppSettings s = settings();
    if (!settings_dialog(shell_, dirs(), s)) return;
    s.window = settings().window;
    s.zoom = settings().zoom;
    settings() = s;
    screen_->set_tube(settings().burn_in == BurnSpeed::Off ? nullptr : &tube_);
    app_.set_sound(settings().sound);
    std::string error;
    if (!save_settings(dirs().settings_file(), settings(), error)) error_box(shell_, error);
}

// The picture now on the tube has been there since the last tick. A gap
// longer than a few ticks (the machine slept) is not counted.
void MainWindow::burn_tick() {
    const auto now = steady::now();
    const double seconds = std::min(2.0, std::chrono::duration<double>(now - tube_exposed_).count());
    tube_exposed_ = now;
    const uint64_t before = tube_.version();
    tube_.expose(screen_->framebuffer(), seconds, settings().burn_in);
    if (tube_.version() != before && settings().burn_in != BurnSpeed::Off) screen_->redraw();
    if (now - tube_saved_ >= std::chrono::minutes(5)) save_tube_file();
}

void MainWindow::save_tube_file() {
    tube_saved_ = steady::now();
    std::string error;
    if (!save_tube(dirs().tube_file(), tube_, error)) LOG_WARN("ui", "%s", error.c_str());
}

void MainWindow::set_burn_speed(BurnSpeed speed) {
    settings().burn_in = speed;
    screen_->set_tube(speed == BurnSpeed::Off ? nullptr : &tube_);
    std::string error;
    if (!save_settings(dirs().settings_file(), settings(), error)) error_box(shell_, error);
}

void MainWindow::replace_tube() {
    if (!ask_yes_no(shell_, "Replace the CRT with a new one? The burn-in of this tube is lost.")) return;
    tube_.reset();
    save_tube_file();
    screen_->redraw();
}

// Once the window is up. A profile on the command line connects (asked
// about when it is not in the profiles folder); otherwise the startup
// profile when one is set and still exists; else the profile manager.
void MainWindow::startup() {
    if (quit_.load() || quitting_) return;
    if (!launch_.profile_path.empty() && !launch_.skip_start_profile) {
        open_profile_file(launch_.profile_path, true);
        screen_->focus();
        return;
    }
    if (std::string why; !launch_.skip_start_profile && settings().startup_open &&
                         !settings().startup_profile.empty() &&
                         UserDirs::valid_profile_name(settings().startup_profile, why) &&
                         dirs().profile_exists(settings().startup_profile)) {
        open_profile_file(dirs().profile_path(settings().startup_profile));
    } else {
        connect_to_profile();
    }
    screen_->focus();
}

void MainWindow::woken() {
    waker_.drain();
    if (emu_.quit_requested() || quit_.load()) {
        quit_now();
        return;
    }
    screen_->poll_generation();
    handle_trust_requests();
}

void MainWindow::quit_now() {
    if (done_) return;
    quitting_ = true;
    cur_.modified = false;
    set_quitting();   // out of any dialog's own loop
    {
        TrustDrain drain(*trust_);
    }
    save_tube_file();
    save_settings_file();
    done_ = true;
}

void MainWindow::close_window() {
    screen_->release_keys();
    if (!quitting_ && !confirm_discard()) return;
    quit_now();
}

void MainWindow::housekeeping() {
    housekeeping_timer_ = 0;
    if (g_signal != 0 && !signal_seen_) {
        signal_seen_ = true;
        LOG_INFO("ui", "signal %d: closing the window", int(g_signal));
    }
    if (emu_.quit_requested() || quit_.load() || signal_seen_) {
        quit_now();
        return;
    }
    screen_->poll_generation();
    housekeeping_timer_ = after(kHousekeepingMs, [this] { housekeeping(); });
}

void MainWindow::status_tick() {
    status_timer_ = 0;
    guarded(shell_, [this] {
        handle_trust_requests();   // a prompt that waited for another dialog to close
        update_status();
        burn_tick();
    });
    if (!done_) status_timer_ = after(kStatusMs, [this] { status_tick(); });
}

void MainWindow::on_wm_close(Widget, XtPointer self, XtPointer) {
    auto* w = static_cast<MainWindow*>(self);
    if (modal_open()) return;   // a dialog first
    guarded(w->shell_, [w] { w->close_window(); });
}

// The desktop session saves: write what a clean exit writes, since the
// process may be ended at once.
void MainWindow::on_session_save(Widget, XtPointer self, XtPointer) {
    auto* w = static_cast<MainWindow*>(self);
    std::string error;
    w->app_.flush_persistent_state(error);   // logs a failure itself
    w->save_tube_file();
    w->save_settings_file();
}

void MainWindow::on_session_die(Widget, XtPointer self, XtPointer) {
    static_cast<MainWindow*>(self)->quit_now();
}

// ---------------------------------------------------------------------------
// Frontend

class MotifFrontend : public Frontend {
public:
    explicit MotifFrontend(MotifLaunch& launch) : launch_(launch) {}

    const char* name() const override { return "motif"; }
    bool run(Application& app, const FrontendOptions& opts, std::string& error) override;
    void request_quit() override {
        quit_.store(true);
        waker_.wake();
    }
    void set_title(const std::string& title) override {
        {
            std::lock_guard<std::mutex> lock(text_mutex_);
            title_ = title;
            text_changed_ = true;
        }
        waker_.wake();
    }
    void set_status(const std::string& status) override {
        {
            std::lock_guard<std::mutex> lock(text_mutex_);
            status_ = status;
            text_changed_ = true;
        }
        waker_.wake();
    }

private:
    static void on_pipe(XtPointer self, int*, XtInputId*);

    MotifLaunch& launch_;
    Waker waker_;
    std::atomic<bool> quit_{false};
    std::mutex text_mutex_;
    std::string title_;
    std::string status_;
    bool text_changed_ = false;
    MainWindow* window_ = nullptr;
};

void MotifFrontend::on_pipe(XtPointer self, int*, XtInputId*) {
    auto* f = static_cast<MotifFrontend*>(self);
    if (!f->window_) {
        f->waker_.drain();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(f->text_mutex_);
        if (f->text_changed_) {
            f->text_changed_ = false;
            f->window_->set_texts(f->title_, f->status_);
        }
    }
    guarded(nullptr, [f] { f->window_->woken(); });
}

bool MotifFrontend::run(Application& app, const FrontendOptions& opts, std::string& error) {
    if (!ui().app) {
        error = "the X display was not opened (motif_prepare)";
        return false;
    }
    SignalScope signals;
    XSetIOErrorHandler(on_x_io_error);
    LOG_INFO("ui", "%s, X server %s %d, %s", XmVERSION_STRING, ServerVendor(ui().dpy), VendorRelease(ui().dpy),
             DisplayString(ui().dpy));

    MainWindow window(app, launch_, opts, quit_, waker_);
    window_ = &window;
    const XtInputId input = XtAppAddInput(ui().app, waker_.read_fd(), reinterpret_cast<XtPointer>(XtInputReadMask),
                                          on_pipe, this);
    after(0, [&window] { guarded(nullptr, [&window] { window.startup(); }); });

    while (!window.done()) XtAppProcessEvent(ui().app, XtIMAll);

    XtRemoveInput(input);
    window_ = nullptr;
    if (!app.emulator().quit_requested()) app.emulator().request_quit(app.emulator().exit_code());
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Launch

namespace {

std::string log_spec() {
    const char* env = std::getenv("EM34XX_LOG");
    return env && *env ? std::string(env) : std::string("info");
}

const char kUsage[] = "Usage: em34xx-motif [PROFILE.em34xx]\n"
                      "\n"
                      "IBM 34xx Display Station Emulator (Motif).\n"
                      "PROFILE  a connection profile to open and connect at start\n"
                      "\n"
                      "  --help       this text\n"
                      "  --version    the version\n"
                      "\n"
                      "Settings, ROM images, the keymap and profiles are kept in\n"
                      "$XDG_DATA_HOME/em34xx (~/.local/share/em34xx), or the folder named by\n"
                      "EM34XX_USER_DIR. EM34XX_LOG sets the log levels (as em34xx --log).\n"
                      "X resources (class Em34xx) set fonts and colours. See docs/frontend-motif.md.\n";

void prepare_error(const std::string& message) {
    std::fprintf(stderr, "em34xx-motif: %s\n", message.c_str());
    error_box(nullptr, message);
}

} // namespace

MotifLaunch::MotifLaunch() = default;
MotifLaunch::~MotifLaunch() { close_ui(); }

bool motif_prepare(int argc, char** argv, MotifLaunch& launch) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") {
            std::fputs(kUsage, stdout);
            return false;
        }
        if (a == "--version") {
            std::printf("em34xx-motif %s\n", EM34XX_VERSION_STRING);
            return false;
        }
        if (launch.profile_path.empty() && !a.empty() && a[0] != '-') {
            launch.profile_path = a;
            continue;
        }
        std::fprintf(stderr, "em34xx-motif: unknown command-line argument: %s\n\n%s", a.c_str(), kUsage);
        launch.exit_code = 2;
        return false;
    }

    std::string error;
    if (!open_ui(error)) {
        std::fprintf(stderr, "em34xx-motif: %s\n", error.c_str());
        launch.exit_code = 2;
        return false;
    }
    if (!screen_visual_ok(ui().dpy, error)) {
        prepare_error("This X display cannot show the terminal: " + error + ".");
        launch.exit_code = 2;
        return false;
    }

    const std::string root = user_folder();
    if (root.empty()) {
        prepare_error("Cannot find the user's data folder (neither EM34XX_USER_DIR, XDG_DATA_HOME nor HOME is set).");
        launch.exit_code = 2;
        return false;
    }
    launch.dirs = std::make_unique<UserDirs>(root);
    if (!launch.dirs->ensure(error)) {
        prepare_error(error);
        launch.exit_code = 2;
        return false;
    }
    if (!load_settings(launch.dirs->settings_file(), launch.settings, error)) {
        error_box(nullptr, error + "\n\nDefault settings are used.");
        launch.settings = AppSettings();
    }

    // The terminal starts as the profile that will be opened describes it,
    // else as the first model whose ROM images are there.
    if (runnable_models().empty()) {
        prepare_error("No terminal model of this build can run yet.");
        launch.exit_code = 2;
        return false;
    }
    Profile start;
    std::string start_name;
    {
        std::string path = launch.profile_path, why, ignored;   // load errors: reported when it is opened
        if (path.empty() && launch.settings.startup_open && !launch.settings.startup_profile.empty() &&
            UserDirs::valid_profile_name(launch.settings.startup_profile, why) &&
            launch.dirs->profile_exists(launch.settings.startup_profile))
            path = launch.dirs->profile_path(launch.settings.startup_profile);
        if (!path.empty()) {
            if (load_profile(path, start, ignored)) start_name = file_stem(path);
            else start = Profile();
        }
    }

    const std::string roms = launch.dirs->roms();
    const std::string wanted = start.variant.empty() ? start.model : start.variant;
    StartModel choice = choose_start_model(start_name.empty() ? std::string() : wanted, roms);
    bool declined = false;
    if (choice.wanted_unready) {
        declined = !ensure_model_roms(nullptr, *launch.dirs, *choice.wanted_unready,
                                      "The profile \"" + start_name + "\"", choice.wanted_variant);
        choice = choose_start_model(wanted, roms);
        if (declined) {
            launch.skip_start_profile = true;
            start = Profile();
        }
    }
    // First start (or ROMs gone): the ROM manager, until one model can run.
    if (!choice.model && !declined && rom_manager_dialog(nullptr, *launch.dirs, nullptr, true))
        choice = choose_start_model(start_name.empty() ? std::string() : wanted, roms);
    if (!choice.model) {
        prepare_error("em34xx-motif needs the ROM images of at least one terminal model to start. Import them when "
                      "you start em34xx-motif again.");
        launch.exit_code = 1;
        return false;
    }
    const Model* model = choice.model;
    const ModelVariant& variant = choice.variant ? *choice.variant : model->default_variant();
    const std::string stored_as = model->storage_name(variant);

    launch.keymap_path.clear();
    std::error_code ec;
    if (std::filesystem::exists(launch.dirs->keymap_file(), ec)) {
        std::string text;
        KeymapFile file;
        if (read_text_file(launch.dirs->keymap_file(), text, error) &&
            parse_keymap_file(text, launch.dirs->keymap_file(), file, error))
            launch.keymap_path = launch.dirs->keymap_file();
        else
            error_box(nullptr, error + "\n\nThe default (PCOMM) keymap is used.");
    }

    launch.args = {"em34xx-motif",
                   "--model",
                   variant.id,
                   "--rom-dir",
                   launch.dirs->roms(),
                   "--keymap",
                   launch.keymap_path.empty() ? std::string("pcomm") : launch.keymap_path,
                   "--nvram",
                   launch.dirs->nvram_file(stored_as),
                   "--eeprom",
                   launch.dirs->eeprom_file(stored_as),
                   "--unmapped",
                   "log",
                   "--log",
                   log_spec(),
                   "--log-file",
                   launch.dirs->root() + "/em34xx-motif.log"};
    if (!start.crt) launch.args.push_back("--no-crt");
    if (!launch.settings.sound) launch.args.push_back("--no-sound");
    if (start.model == model->info().name && !start.phosphor.empty() && variant.phosphor(start.phosphor)) {
        launch.args.push_back("--phosphor");
        launch.args.push_back(start.phosphor);
    }
    return true;
}

std::unique_ptr<Frontend> make_motif_frontend(MotifLaunch& launch) { return std::make_unique<MotifFrontend>(launch); }

int motif_run(Application& app, MotifLaunch& launch) {
    std::vector<char*> argv;
    for (std::string& a : launch.args) argv.push_back(&a[0]);
    argv.push_back(nullptr);
    app.enable_output_tray();   // the printer on the port, its jobs in the profile's tray
    if (!app.start(int(launch.args.size()), argv.data())) {
        if (!app.last_error().empty()) error_box(nullptr, app.last_error());
        return app.exit_code();
    }
    return app.run();
}

void motif_fatal_box(const std::string& message) {
    std::fprintf(stderr, "em34xx-motif: %s\n", message.c_str());
    if (ui().app) error_box(nullptr, message);
}

} // namespace em34xx
