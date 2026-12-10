// SPDX-License-Identifier: GPL-3.0-or-later
// Plays the station conformance vectors (tests/station_vectors/*.vec, format
// in docs/spec/3487-station.md, "Vector format") against two stations:
//   3487  the emulated IBM 3487 running its own firmware (the reference),
//   fake  FakeStation (tests/fake_station.*), written from the PAI.
// It acts as the workstation controller: every message it sends is one the
// vector names, nothing is added except the polls of `settle`, `wait` and
// the power-up search.
#include "fake_station.hpp"

#include "hw/display_controller.hpp"
#include "hw/keyboard_interface.hpp"
#include "hw/system_gate_array.hpp"
#include "input/set3_keyboard.hpp"
#include "machine/machine.hpp"
#include "machine/twinax_port.hpp"
#include "models/model.hpp"
#include "rom/romset.hpp"
#include "util/log.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace em34xx;
namespace fs = std::filesystem;

namespace {

// ---------------------------------------------------------------------------
// Vectors

struct Step {
    int line = 0;
    std::vector<std::string> w;   // the words of the line
};

struct Vector {
    std::string file, id, title;
    std::vector<std::string> covers;
    std::vector<std::string> skip;   // back ends this vector is not for
    std::string variant;             // 3487 variant the vector needs ("" = the runner's)
    std::string layout;              // keyboard layout the vector needs ("" = us)
    std::vector<Step> steps;
};

std::vector<std::string> words(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    for (char c : line) {
        if (c == '"') {
            quoted = !quoted;
            cur += c;
        } else if (!quoted && c == '#') {
            break;
        } else if (!quoted && (c == ' ' || c == '\t' || c == '\r')) {
            if (!cur.empty()) out.push_back(cur), cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool load_vector(const std::string& path, Vector& v, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    v.file = path;
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        ++n;
        std::vector<std::string> w = words(line);
        if (w.empty()) continue;
        if (w[0] == "vector" && w.size() == 2) v.id = w[1];
        else if (w[0] == "title") v.title = line.substr(line.find("title") + 6);
        else if (w[0] == "covers") v.covers.assign(w.begin() + 1, w.end());
        else if (w[0] == "skip") v.skip.assign(w.begin() + 1, w.end());
        else if (w[0] == "level") continue;
        else if (w[0] == "variant" && w.size() == 2) v.variant = w[1];
        else if (w[0] == "keyboard-layout" && w.size() == 2) v.layout = w[1];
        else v.steps.push_back(Step{n, w});
    }
    if (v.id.empty()) {
        error = path + ": no 'vector' line";
        return false;
    }
    return true;
}

bool hex_byte(const std::string& s, uint8_t& out) {
    if (s.empty() || s.size() > 2) return false;
    char* end = nullptr;
    const unsigned long x = std::strtoul(s.c_str(), &end, 16);
    if (*end) return false;
    out = uint8_t(x);
    return true;
}

// A byte pattern: XX, XX/MM (value under mask) or .. (anything).
struct Pattern {
    uint8_t value = 0, mask = 0xFF;
    bool negate = false;
    bool match(uint8_t b) const { return ((b & mask) == (value & mask)) != negate; }
};

bool parse_pattern(const std::string& s, Pattern& p) {
    if (s == "..") {
        p.mask = 0;
        return true;
    }
    if (s.size() > 1 && s[0] == '!') {
        p.negate = true;
        return parse_pattern(s.substr(1), p) && (p.negate = true);
    }
    const size_t slash = s.find('/');
    if (slash == std::string::npos) return hex_byte(s, p.value);
    return hex_byte(s.substr(0, slash), p.value) && hex_byte(s.substr(slash + 1), p.mask);
}

std::string hex(const TwinaxMessage& m, bool addresses) {
    std::string s;
    char buf[16];
    for (const TwinaxFrame& f : m) {
        if (addresses) std::snprintf(buf, sizeof buf, "%s%02X/%u", s.empty() ? "" : " ", f.data, f.address);
        else std::snprintf(buf, sizeof buf, "%s%02X", s.empty() ? "" : " ", f.data);
        s += buf;
    }
    return s.empty() ? "(empty)" : s;
}

// ---------------------------------------------------------------------------
// Stations

struct Screen {
    bool known = false;
    int rows = 0, cols = 0;
    int cursor_row = -1, cursor_col = -1;
    std::vector<uint8_t> chars;   // main window, row by row
    std::vector<uint8_t> attrs;   // hardware attribute byte of each cell (emulator only)
    std::vector<uint8_t> exts;    // extension byte (emulator only)
    int cursor_shown = -1;        // 1 shown, 0 not, -1 unknown
    std::vector<uint8_t> status;  // the status line's characters (emulator only)
    std::vector<uint8_t> status_attrs, status_exts;   // and their attribute and extension bytes
};

class Station {
public:
    virtual ~Station() = default;
    virtual const char* name() const = 0;
    // Power the station on and wait until it answers a poll at `addr`; the
    // first answer becomes the last response. False if it never answers.
    // Power on and poll until the station answers. With boot_ms > 0, power on
    // and let boot_ms pass with the line silent instead (no answer needed).
    virtual bool power_on(uint8_t addr, std::string& error, unsigned boot_ms = 0) = 0;
    // Power off, keeping what the station saved, and on again (as power_on).
    virtual bool power_cycle(uint8_t addr, std::string& error, unsigned boot_ms = 0) {
        return power_on(addr, error, boot_ms);
    }
    // Bytes the station sent to its printer port since the last call; a
    // printer that is not ready takes none.
    virtual std::vector<uint8_t> take_printed() { return {}; }
    virtual void set_printer(bool attached, bool ready) { (void)attached, (void)ready; }
    // Send one message; returns the station's response, if any.
    virtual std::optional<TwinaxMessage> transact(const TwinaxMessage& msg) = 0;
    // Let `ms` of station time pass with the line idle.
    virtual void idle(unsigned ms) = 0;
    virtual Screen screen() = 0;
    // Sound since the last call: alarm tone starts and speaker pulses/clicks.
    struct Sound {
        unsigned tones = 0, clicks = 0;
    };
    virtual Sound take_sound() { return {}; }
    // How the station has set up its keyboard: the typematic byte, each
    // key's mode (0 make only, 1 typematic, 2 make/break, 3 both) and the
    // indicator LEDs. Empty if unknown.
    struct KeyboardSetup {
        bool known = false;
        uint8_t typematic = 0, leds = 0, set = 0;
        std::array<uint8_t, 256> modes{};
    };
    virtual KeyboardSetup keyboard_setup() { return {}; }
    // Save the picture as a PPM (exploration only; not for expectations).
    virtual bool screenshot(const std::string& path) { (void)path; return false; }
    // A key of the station's own keyboard, by its set-3 position code.
    // False if the station has no keyboard model.
    virtual bool key(uint8_t code, bool down) { (void)code; (void)down; return false; }
};

// The emulated 3487.
class VectorHost : public TwinaxHost {
public:
    const char* kind() const override { return "vectors"; }
    std::string describe() const override { return "twinax: conformance vector runner\n"; }
    void advance(uint64_t ns) override { now_ns = ns; }
    bool to_station(TwinaxMessage& out) override {
        if (!pending || in_flight) return false;
        out = *pending;
        pending.reset();
        in_flight = true;
        return true;
    }
    void from_station(const TwinaxMessage& msg) override {
        response = msg;
        in_flight = false;
        done = true;
    }
    void no_response() override {
        response.reset();
        in_flight = false;
        done = true;
    }

    uint64_t now_ns = 0;
    std::optional<TwinaxMessage> pending;
    bool in_flight = false;
    bool done = false;
    std::optional<TwinaxMessage> response;
};

class SoundCounter : public AudioSink {
public:
    void tone(bool on, double) override { if (on) ++s.tones; }
    void speaker(bool on) override { if (on) ++s.clicks; }
    void click() override { ++s.clicks; }
    Station::Sound s;
};

class CapturePrinter : public ParallelDevice {
public:
    void strobe(uint8_t data) override { bytes.push_back(data); }
    void init() override { ++inits; }
    ParallelStatus status() const override {
        ParallelStatus st;
        st.busy = !ready;
        st.selected = ready;
        st.error = !ready;
        return st;
    }
    std::vector<uint8_t> bytes;
    unsigned inits = 0;
    bool ready = true;
};

class Emulated3487 : public Station {
public:
    Emulated3487(std::string rom_dir, std::string nvram, std::string variant, std::string keyboard, std::string layout)
        : rom_dir_(std::move(rom_dir)), nvram_src_(std::move(nvram)), variant_(std::move(variant)),
          keyboard_(std::move(keyboard)), layout_(std::move(layout)) {}
    ~Emulated3487() override {
        machine_.reset();
        if (!nvram_copy_.empty()) fs::remove(nvram_copy_);
    }
    const char* name() const override { return "3487"; }

    bool power_on(uint8_t addr, std::string& error, unsigned boot_ms = 0) override {
        const Model* model = find_model("ibm-3487");
        if (!model) {
            error = "no 3487 model in this build";
            return false;
        }
        TerminalOptions opt;
        opt.variant = variant_;
        if (!keyboard_.empty()) opt.keyboard_type = keyboard_;
        if (!layout_.empty()) opt.keyboard_layout = layout_;
        if (!nvram_src_.empty() && reuse_nvram_) {
            opt.nvram_path = nvram_copy_;
        } else if (!nvram_src_.empty()) {
            // Every vector starts from the same saved setup; the firmware may
            // write to its copy.
            nvram_copy_ = (fs::temp_directory_path() / ("em34xx-vec-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".nvram")).string();
            std::error_code ec;
            fs::copy_file(nvram_src_, nvram_copy_, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                error = "cannot copy " + nvram_src_ + ": " + ec.message();
                return false;
            }
            opt.nvram_path = nvram_copy_;
        }
        std::vector<LoadedRom> roms;
        std::vector<std::string> warnings;
        const ModelInfo& info = model->info();
        if (!load_roms(rom_dir_, info.roms_of(model->variant_for(opt)), info.known_bad_roms, false, roms, warnings,
                       error))
            return false;
        machine_ = std::make_unique<Machine>(info);
        machine_->set_options(opt);
        model->build(*machine_, roms);
        machine_->bus().set_policy(UnmappedPolicy::Ignore);
        auto host = std::make_unique<VectorHost>();
        host_ = host.get();
        machine_->set_line_host(std::move(host));
        machine_->set_audio_sink(&sound_);
        if (printer_attached_) machine_->set_parallel_device(&printer_);
        machine_->reset();
        display_ = dynamic_cast<DisplayController*>(machine_->find_device("display"));
        if (auto* sys = dynamic_cast<SystemGateArray*>(machine_->find_device("system")))
            keyboard_dev_ = &sys->keyboard_interface().keyboard();

        if (boot_ms) {
            idle(boot_ms);
            return true;
        }
        // A controller looks for an absent station every 500 ms.
        const uint64_t limit = 120'000'000'000ull;
        while (host_->now_ns < limit) {
            std::optional<TwinaxMessage> r = transact(TwinaxMessage{TwinaxFrame{0x10, addr}});
            if (r) {
                first_ = *r;
                first_ms_ = host_->now_ns / 1'000'000;
                return true;
            }
            idle(500);
        }
        error = "the station did not answer within 120 s";
        return false;
    }

    std::optional<TwinaxMessage> transact(const TwinaxMessage& msg) override {
        host_->pending = msg;
        host_->done = false;
        const uint64_t start = host_->now_ns;
        while (!host_->done) {
            run_slice();
            if (host_->now_ns - start > 2'000'000'000ull) {   // the line never took the message
                host_->pending.reset();
                return std::nullopt;
            }
        }
        return host_->response;
    }

    void idle(unsigned ms) override {
        const uint64_t until = host_->now_ns + uint64_t(ms) * 1'000'000ull;
        while (host_->now_ns < until) run_slice();
    }

    Screen screen() override {
        Screen s;
        if (!display_) return s;
        const DisplayController::Geometry g = display_->geometry();
        s.known = true;
        s.rows = g.rows;
        s.cols = g.cols;
        s.cursor_col = display_->peek8(0x17);
        s.cursor_row = display_->peek8(0x18);
        s.cursor_shown = display_->cursor_on() ? 1 : 0;
        for (int i = 0; g.status_rows && i < g.cols; ++i) {
            const uint32_t a = g.status_start + uint32_t(i) * 3;
            s.status.push_back(machine_->bus().peek8(a));
            s.status_attrs.push_back(machine_->bus().peek8(a + 1));
            s.status_exts.push_back(machine_->bus().peek8(a + 2));
        }
        for (int i = 0; i < g.rows * g.cols; ++i) {
            const uint32_t a = g.main_start + uint32_t(i) * 3;
            s.chars.push_back(machine_->bus().peek8(a));
            s.attrs.push_back(machine_->bus().peek8(a + 1));
            s.exts.push_back(machine_->bus().peek8(a + 2));
        }
        return s;
    }

    KeyboardSetup keyboard_setup() override {
        KeyboardSetup k;
        if (!keyboard_dev_) return k;
        k.known = true;
        k.typematic = keyboard_dev_->typematic();
        k.leds = keyboard_dev_->leds();
        k.set = keyboard_dev_->requested_set();
        for (unsigned c = 0; c < 256; ++c) k.modes[c] = uint8_t(keyboard_dev_->key_mode(uint8_t(c)));
        return k;
    }

    bool power_cycle(uint8_t addr, std::string& error, unsigned boot_ms = 0) override {
        if (machine_ && machine_->nvram() && !nvram_copy_.empty()) {
            if (!machine_->nvram()->nv_save(nvram_copy_, error)) return false;
        }
        machine_.reset();
        reuse_nvram_ = !nvram_copy_.empty();
        const bool ok = power_on(addr, error, boot_ms);
        reuse_nvram_ = false;
        return ok;
    }

    std::vector<uint8_t> take_printed() override {
        std::vector<uint8_t> t;
        t.swap(printer_.bytes);
        return t;
    }
    void set_printer(bool attached, bool ready) override {
        printer_attached_ = attached;
        printer_.ready = ready;
        if (machine_) machine_->set_parallel_device(attached ? &printer_ : nullptr);
    }

    Sound take_sound() override {
        const Sound t = sound_.s;
        sound_.s = Sound{};
        return t;
    }

    bool screenshot(const std::string& path) override {
        Framebuffer fb;
        machine_->render(fb);
        std::ofstream o(path, std::ios::binary);
        o << "P6\n" << fb.width << " " << fb.height << "\n255\n";
        for (uint32_t px : fb.pixels) {
            const char rgb[3] = {char(px >> 16), char(px >> 8), char(px)};
            o.write(rgb, 3);
        }
        return bool(o);
    }

    bool key(uint8_t code, bool down) override {
        if (!keyboard_dev_) return false;
        keyboard_dev_->key(code, down);
        return true;
    }

    std::optional<TwinaxMessage> first_;
    uint64_t first_ms_ = 0;   // emulated time of the first answer

private:
    void run_slice() {
        static const std::atomic<bool> no_stop{false};
        machine_->run(4000, no_stop);
    }

    std::string rom_dir_, nvram_src_, variant_, keyboard_, layout_, nvram_copy_;
    Set3Keyboard* keyboard_dev_ = nullptr;
    SoundCounter sound_;
    CapturePrinter printer_;
    bool printer_attached_ = true, reuse_nvram_ = false;
    std::unique_ptr<Machine> machine_;
    VectorHost* host_ = nullptr;
    DisplayController* display_ = nullptr;
};

// FakeStation, as the controller unit tests use it.
class Fake : public Station {
public:
    const char* name() const override { return "fake"; }
    bool power_on(uint8_t addr, std::string&, unsigned = 0) override {
        test::FakeStationOptions o;
        o.model_id = 0x24;
        o.keyboard_id = 0x82;
        st_ = std::make_unique<test::FakeStation>(addr, o);
        return true;
    }
    std::optional<TwinaxMessage> transact(const TwinaxMessage& msg) override {
        TwinaxMessage r;
        if (st_->receive(msg, r)) return r;
        return std::nullopt;
    }
    void idle(unsigned) override {}
    Screen screen() override {
        Screen s;
        s.known = true;
        s.rows = int(st_->rows());
        s.cols = int(st_->cols());
        s.cursor_row = int(st_->cursor() / st_->cols());
        s.cursor_col = int(st_->cursor() % st_->cols());
        for (uint8_t b : st_->ps()) s.chars.push_back(b);
        return s;
    }

private:
    std::unique_ptr<test::FakeStation> st_;
};

// The look of a drawn cell from its attribute and extension bytes, as the
// 3486-family display controller draws them (src/hw/display_controller.cpp,
// board layout in src/models/board_3486.hpp): attribute bit 01 reverse,
// 02 high intensity (monochrome), 04 underline, 08 blink, 10 column
// separators, 20 non-display; colour units take the guns from the extension
// byte (08 red, 04 green, 02 blue).
std::vector<std::string> cell_look(uint8_t attr, uint8_t ext, bool colour) {
    std::vector<std::string> l;
    if (attr & 0x20) {
        l.push_back("hidden");
        if (attr & 0x10) l.push_back("colsep");
        return l;
    }
    if (attr & 0x01) l.push_back("reverse");
    if (!colour && (attr & 0x02)) l.push_back("high");
    if (attr & 0x04) l.push_back("underline");
    if (attr & 0x08) l.push_back("blink");
    if (attr & 0x10) l.push_back("colsep");
    if (colour) {
        static const char* const kGuns[8] = {"black", "blue", "green", "turquoise", "red", "pink", "yellow", "white"};
        l.push_back(kGuns[((ext & 0x08) ? 4 : 0) | ((ext & 0x04) ? 2 : 0) | ((ext & 0x02) ? 1 : 0)]);
    }
    return l;
}

// ---------------------------------------------------------------------------
// Playing a vector

struct Outcome {
    bool pass = true;
    bool skipped = false;
    std::vector<std::string> failures;
    std::vector<std::string> log;   // what came back, step by step
};

class Player {
public:
    Player(Station& st, Outcome& out, bool colour) : st_(st), out_(out), colour_(colour) {}

    void play(const Vector& v) {
        for (const Step& s : v.steps) {
            if (!step(s)) {
                if (!fatal_.empty()) fail(s, fatal_);
                return;
            }
        }
    }

private:
    void fail(const Step& s, const std::string& what) {
        out_.pass = false;
        out_.failures.push_back("line " + std::to_string(s.line) + ": " + what);
    }
    void note(const std::string& t) { out_.log.push_back(t); }

    TwinaxMessage message(const std::vector<std::string>& w, size_t from, uint8_t addr, bool& ok) {
        TwinaxMessage m;
        ok = true;
        for (size_t i = from; i < w.size(); ++i) {
            uint8_t b = 0;
            const size_t slash = w[i].find('/');
            if (slash != std::string::npos) {   // explicit data/address
                uint8_t a = 0;
                if (!hex_byte(w[i].substr(0, slash), b) || !hex_byte(w[i].substr(slash + 1), a) || a > 7) ok = false;
                m.push_back(TwinaxFrame{b, a});
                continue;
            }
            if (!hex_byte(w[i], b)) ok = false;
            m.push_back(TwinaxFrame{b, addr});
        }
        if (m.size() > 1 && w.back().find('/') == std::string::npos) m.back().address = 7;
        return m;
    }

    void record(const std::string& what, const std::optional<TwinaxMessage>& r) {
        prev_ = last_;
        last_ = r;
        note(what + " -> " + (r ? hex(*r, true) : std::string("no response")));
    }

    bool settle(const Step& s, unsigned max_polls, uint8_t poll) {
        for (unsigned i = 0; i < max_polls; ++i) {
            std::optional<TwinaxMessage> r = st_.transact(TwinaxMessage{TwinaxFrame{poll, addr_}});
            if (r && !r->empty() && !(r->front().data & 0x80)) {
                record("settle (" + std::to_string(i + 1) + " polls)", r);
                busy_polls_ = i;
                return true;
            }
            st_.idle(1);
        }
        record("settle", std::nullopt);
        fail(s, "station still busy or silent after " + std::to_string(max_polls) + " polls");
        return false;
    }

    bool match(const std::vector<std::string>& pats, size_t from, const TwinaxMessage& m, bool addresses,
               std::string& why) {
        size_t n = 0;
        bool open = false;
        for (size_t i = from; i < pats.size(); ++i, ++n) {
            if (pats[i] == "*") {
                open = true;
                break;
            }
            if (n >= m.size()) {
                why = "response shorter than expected";
                return false;
            }
            std::string p = pats[i];
            if (addresses) {
                const size_t at = p.rfind('/');
                if (at == std::string::npos || at + 2 != p.size()) {
                    why = "frame pattern needs data/address";
                    return false;
                }
                if (p[at + 1] != '.' && unsigned(p[at + 1] - '0') != m[n].address) {
                    why = "frame " + std::to_string(n) + " address";
                    return false;
                }
                p = p.substr(0, at);
            }
            Pattern pt;
            if (!parse_pattern(p, pt)) {
                why = "bad pattern " + pats[i];
                return false;
            }
            if (!pt.match(m[n].data)) {
                why = "byte " + std::to_string(n);
                return false;
            }
        }
        if (!open && n != m.size()) {
            why = "response longer than expected";
            return false;
        }
        return true;
    }

    bool step(const Step& s) {
        const std::vector<std::string>& w = s.w;
        const std::string& op = w[0];
        bool ok = true;
        if (op == "setting") {   // setting NAME VALUE: the saved setup the station powers on with
            if (w.size() != 3) return fatal("setting NAME VALUE");
            if (started_) return fatal("setting must come before start");
            settings_[w[1]] = w[2];
            return true;
        }
        if (op == "change") {   // change NAME VALUE: change an online setting now, on line
            if (w.size() != 3) return fatal("change NAME VALUE");
            if (!started_) return fatal("change comes after start");
            std::vector<SetupVisit> visits;
            std::string error;
            if (!plan_settings({{w[1], w[2]}}, visits, error)) return fatal(error);
            for (const SetupVisit& v : visits) {
                if (v.offline) return fatal(w[1] + " is an offline setting: use setting before start");
                online_visit(v, [&](unsigned ms) { poll_for(ms); });
            }
            note("changed " + w[1] + " through the reference's setup");
            return true;
        }
        if (op == "start") {
            if (w.size() < 2) return fatal("start power|online [address] | start boot MS");
            std::string error;
            started_ = true;
            if (!settings_.empty()) {
                if (!apply_settings(error)) return fatal(error);
            }
            if (w[1] == "boot") {   // start boot MS: power on, the line silent for MS ms
                if (w.size() != 3) return fatal("start boot MS");
                addr_ = 0;
                if (!st_.power_on(addr_, error, unsigned(std::stoul(w[2])))) return fatal(error);
                last_.reset();
                return true;
            }
            addr_ = w.size() > 2 ? uint8_t(std::stoi(w[2])) : 0;
            if (!(settings_.empty() ? st_.power_on(addr_, error) : st_.power_cycle(addr_, error))) return fatal(error);
            if (auto* e = dynamic_cast<Emulated3487*>(&st_)) {
                last_ = e->first_;
                note("first answer at " + std::to_string(e->first_ms_) + " ms");
            }
            else last_ = st_.transact(TwinaxMessage{TwinaxFrame{0x10, addr_}});
            record("power-up poll", last_);
            if (w[1] == "online") {
                record("set mode", st_.transact(TwinaxMessage{TwinaxFrame{0x13, addr_}, TwinaxFrame{0x00, 7}}));
                return settle(s, 100, 0x30);
            }
            return w[1] == "power" || fatal("start power|online");
        }
        if (op == "send") {
            TwinaxMessage m = message(w, 1, addr_, ok);
            if (!ok || m.empty()) return fatal("bad frame list");
            record("send " + hex(m, false), st_.transact(m));
            return true;
        }
        if (op == "read") {   // read CMD...: queue the read, settle, Activate Read
            TwinaxMessage m = message(w, 1, addr_, ok);
            if (!ok || m.empty()) return fatal("bad frame list");
            record("send " + hex(m, false), st_.transact(m));
            if (!settle(s, 100, 0x30)) return false;
            record("activate read", st_.transact(TwinaxMessage{TwinaxFrame{0x00, addr_}}));
            return true;
        }
        if (op == "poll") {
            uint8_t c = 0x30;
            for (size_t i = 1; i < w.size(); ++i) {
                if (w[i] == "noack") c &= uint8_t(~0x20);
                else if (w[i] == "rlpe") c |= 0x40;
                else return fatal("poll [noack] [rlpe]");
            }
            record(c == 0x30 ? "poll" : "poll " + hex(TwinaxMessage{TwinaxFrame{c, 0}}, false),
                   st_.transact(TwinaxMessage{TwinaxFrame{c, addr_}}));
            return true;
        }
        if (op == "settle") {
            unsigned max = 100;
            uint8_t poll = 0x30;
            for (size_t i = 1; i < w.size(); ++i) {
                if (w[i] == "noack") poll = 0x10;
                else max = unsigned(std::stoul(w[i]));
            }
            return settle(s, max, poll);
        }
        if (op == "wait") {
            if (w.size() != 2) return fatal("wait MS");
            const unsigned ms = unsigned(std::stoul(w[1]));
            // A controller keeps polling; these polls do not acknowledge, so
            // a pending keystroke stays pending.
            for (unsigned t = 0; t < ms; t += 25) {
                st_.idle(25);
                st_.transact(TwinaxMessage{TwinaxFrame{0x10, addr_}});
            }
            return true;
        }
        if (op == "await") {   // await [SECONDS]: poll every 500 ms until the station answers
            const unsigned max_ms = w.size() > 1 ? unsigned(std::stoul(w[1])) * 1000 : 120000;
            for (unsigned t = 0; t <= max_ms; t += 500) {
                std::optional<TwinaxMessage> r = st_.transact(TwinaxMessage{TwinaxFrame{0x10, addr_}});
                if (r) {
                    record("await (" + std::to_string(t) + " ms)", r);
                    awaited_ms_ = t;
                    return true;
                }
                st_.idle(500);
            }
            record("await", std::nullopt);
            fail(s, "no answer within " + std::to_string(max_ms / 1000) + " s");
            return false;
        }
        if (op == "key-wait") {   // key-wait [MS [XX]]: poll without acknowledge until byte 2 is XX (default: not 00)
            const unsigned max_ms = w.size() > 1 ? unsigned(std::stoul(w[1])) : 200;
            uint8_t want = 0;
            const bool exact = w.size() > 2;
            if (exact && !hex_byte(w[2], want)) return fatal("key-wait [MS [XX]]");
            for (unsigned t = 0; t <= max_ms; t += 5) {
                std::optional<TwinaxMessage> r = st_.transact(TwinaxMessage{TwinaxFrame{0x10, addr_}});
                if (r && r->size() == 2 && (exact ? r->back().data == want : r->back().data != 0)) {
                    record("key-wait (" + std::to_string(t) + " ms)", r);
                    return true;
                }
                if (r) prev_ = last_, last_ = r;
                st_.idle(5);
            }
            record("key-wait", std::nullopt);
            fail(s, "no keystroke within " + std::to_string(max_ms) + " ms");
            return false;
        }
        if (op == "keys") {   // keys MS: poll with acknowledge for MS ms, collecting every new byte 2
            if (w.size() != 2) return fatal("keys MS");
            const unsigned ms = unsigned(std::stoul(w[1]));
            keys_.clear();
            std::string seen;
            for (unsigned t = 0; t < ms; t += 10) {
                std::optional<TwinaxMessage> r = st_.transact(TwinaxMessage{TwinaxFrame{0x30, addr_}});
                if (r && r->size() == 2) {
                    const bool level = r->front().data & 1;
                    if (r->back().data != 0 && (!have_level_ || level != key_level_)) {
                        keys_.push_back(r->back().data);
                        char b[4];
                        std::snprintf(b, sizeof b, "%02X ", r->back().data);
                        seen += b;
                    }
                    key_level_ = level;
                    have_level_ = true;
                }
                st_.idle(10);
            }
            note("keys: " + (seen.empty() ? std::string("none") : seen));
            return true;
        }
        if (op == "quiet") {   // no traffic at all
            if (w.size() != 2) return fatal("quiet MS");
            st_.idle(unsigned(std::stoul(w[1])));
            return true;
        }
        if (op == "restart") {   // restart power|online [A] | restart boot MS: power-cycle, keeping the saved setup
            if (w.size() < 2) return fatal("restart power|online [A] | restart boot MS");
            std::string error;
            const bool boot = w[1] == "boot";
            if (!boot) addr_ = w.size() > 2 ? uint8_t(std::stoi(w[2])) : 0;
            if (!st_.power_cycle(addr_, error, boot ? unsigned(std::stoul(w.at(2))) : 0)) return fatal(error);
            if (boot) {
                last_.reset();
                return true;
            }
            if (auto* e = dynamic_cast<Emulated3487*>(&st_)) last_ = e->first_;
            record("power-up poll", last_);
            if (w[1] == "online") {
                record("set mode", st_.transact(TwinaxMessage{TwinaxFrame{0x13, addr_}, TwinaxFrame{0x00, 7}}));
                return settle(s, 100, 0x30);
            }
            return true;
        }
        if (op == "address") {   // address A: talk to station address A from now on
            if (w.size() != 2) return fatal("address A");
            addr_ = uint8_t(std::stoi(w[1]));
            return true;
        }
        if (op == "printer") {   // printer attached|ready|busy|absent
            if (w.size() != 2) return fatal("printer attached|ready|busy|absent");
            st_.set_printer(w[1] != "absent", w[1] == "attached" || w[1] == "ready");
            return true;
        }
        if (op == "type") {   // type CODE...: tap each key position, 150 ms apart, polling without acknowledge
            for (size_t i = 1; i < w.size(); ++i) {
                uint8_t c = 0;
                if (!hex_byte(w[i], c)) return fatal("type CODE...");
                st_.key(c, true);
                st_.key(c, false);
                st_.idle(150);
            }
            return true;
        }
        if (op == "screenshot") {   // screenshot FILE.ppm: for exploration
            if (w.size() != 2) return fatal("screenshot FILE");
            if (!st_.screenshot(w[1])) note("no screenshot from this station");
            return true;
        }
        if (op == "show" && w.size() == 2 && w[1] == "printed") {   // print (and forget) what was printed
            const std::vector<uint8_t> b = st_.take_printed();
            std::string t = "printed " + std::to_string(b.size()) + " bytes:";
            char x[4];
            for (uint8_t c : b) std::snprintf(x, sizeof x, " %02X", c), t += x;
            note(t);
            return true;
        }
        if (op == "show" && w.size() == 2 && w[1] == "keyboard") {
            const Station::KeyboardSetup k = st_.keyboard_setup();
            if (!k.known) return note("keyboard: unknown"), true;
            char b[64];
            std::snprintf(b, sizeof b, "keyboard: typematic %02X, leds %02X, set %02X, modes", k.typematic, k.leds, k.set);
            std::string t = b;
            for (unsigned c = 1; c < 0x90; ++c) std::snprintf(b, sizeof b, " %02X:%u", c, k.modes[c]), t += b;
            note(t);
            return true;
        }
        if (op == "show") {   // show ROW [ROWS]: log characters (and attributes) for exploration
            const Screen sc = st_.screen();
            const int r0 = w.size() > 1 ? std::stoi(w[1]) : 0, n = w.size() > 2 ? std::stoi(w[2]) : 1;
            for (int r = r0; r < r0 + n && r < sc.rows; ++r) {
                std::string t;
                char b[8];
                for (int c = 0; c < sc.cols; ++c) {
                    const size_t i = size_t(r * sc.cols + c);
                    std::snprintf(b, sizeof b, "%02X", sc.chars[i]);
                    t += b;
                    if (!sc.attrs.empty()) {
                        std::snprintf(b, sizeof b, ":%02X%02X", sc.attrs[i], sc.exts[i]);
                        t += b;
                    }
                    t += ' ';
                }
                note("row " + std::to_string(r) + ": " + t);
            }
            std::string st;
            char sb[8];
            for (uint8_t b : sc.status) std::snprintf(sb, sizeof sb, "%02X ", b), st += sb;
            note("status line: " + st);
            if (!sc.status_attrs.empty()) {
                std::string sl;
                for (size_t i = 0; i < sc.status_attrs.size(); ++i)
                    std::snprintf(sb, sizeof sb, "%02X%02X ", sc.status_attrs[i], sc.status_exts[i]), sl += sb;
                note("status looks: " + sl);
            }
            note("cursor " + std::to_string(sc.cursor_row) + "," + std::to_string(sc.cursor_col) + (sc.cursor_shown == 1 ? " shown" : " hidden") + " size " +
                 std::to_string(sc.rows) + "x" + std::to_string(sc.cols));
            return true;
        }
        if (op == "key") {   // key down|up|tap CODE: a key of the station's keyboard (set-3 position)
            uint8_t code = 0;
            if (w.size() != 3 || !hex_byte(w[2], code)) return fatal("key down|up|tap CODE");
            const bool tap = w[1] == "tap";
            if (!tap && w[1] != "down" && w[1] != "up") return fatal("key down|up|tap CODE");
            if (!st_.key(code, tap || w[1] == "down")) return fatal("this station has no keyboard model");
            note("key " + w[1] + " " + w[2]);
            if (tap) {
                st_.idle(50);
                st_.key(code, false);
            }
            return true;
        }
        if (op == "expect") return expect(s);
        return fatal("unknown step '" + op + "'");
    }

    bool expect(const Step& s) {
        const std::vector<std::string>& w = s.w;
        if (w.size() < 2) return fatal("expect what?");
        const std::string& what = w[1];
        std::string why;
        if (what == "none") {
            if (last_) fail(s, "expected no response, got " + hex(*last_, true));
            return true;
        }
        if (what == "resp" || what == "frames") {
            if (!last_) {
                fail(s, "expected a response, got none");
                return true;
            }
            if (!match(w, 2, *last_, what == "frames", why))
                fail(s, "response " + hex(*last_, true) + " does not match (" + why + ")");
            return true;
        }
        if (what == "printed") {
            // What the station sent to its printer port since `expect printed
            // reset` (or the start): none | length N | contains P... |
            // ends P.... "contains" and "ends" let a vector check the text
            // and control bytes of a print without its other content.
            const std::vector<uint8_t> more = st_.take_printed();
            printed_.insert(printed_.end(), more.begin(), more.end());
            if (w.size() < 3) return fatal("expect printed reset|none|length N|contains P...|ends P...");
            auto find_at = [&](size_t from, size_t at, bool anchor_end) {
                const size_t n = w.size() - from;
                if (printed_.size() < n) return false;
                for (size_t start = anchor_end ? printed_.size() - n : at; start + n <= printed_.size(); ++start) {
                    bool ok2 = true;
                    for (size_t k = 0; k < n && ok2; ++k) {
                        Pattern pat;
                        if (!parse_pattern(w[from + k], pat)) return false;
                        ok2 = pat.match(printed_[start + k]);
                    }
                    if (ok2) return true;
                    if (anchor_end) break;
                }
                return false;
            };
            if (w[2] == "reset") printed_.clear();
            else if (w[2] == "none") {
                if (!printed_.empty()) fail(s, "printed " + std::to_string(printed_.size()) + " bytes");
            } else if (w[2] == "length" && w.size() == 4) {
                if (printed_.size() != std::stoul(w[3])) fail(s, "printed " + std::to_string(printed_.size()) + " bytes");
            } else if (w[2] == "contains" && w.size() > 3) {
                if (!find_at(3, 0, false)) fail(s, "printed bytes do not contain that sequence");
            } else if (w[2] == "ends" && w.size() > 3) {
                if (!find_at(3, 0, true)) fail(s, "printed bytes do not end with that sequence");
            } else return fatal("expect printed reset|none|length N|contains P...|ends P...");
            return true;
        }
        if (what == "answer-ms") {   // expect answer-ms MIN MAX: when the station first answered after power-on
            if (w.size() != 4) return fatal("expect answer-ms MIN MAX");
            auto* e = dynamic_cast<Emulated3487*>(&st_);
            if (!e) {
                fail(s, "this station does not report its start-up time");
                return true;
            }
            const uint64_t lo = std::stoull(w[2]), hi = std::stoull(w[3]);
            if (e->first_ms_ < lo || e->first_ms_ > hi) fail(s, "first answer at " + std::to_string(e->first_ms_) + " ms");
            return true;
        }
        if (what == "keyboard") {   // expect keyboard set|typematic XX | mode CODE N
            const Station::KeyboardSetup k = st_.keyboard_setup();
            if (!k.known) {
                fail(s, "this station has no keyboard model");
                return true;
            }
            uint8_t a = 0, b = 0;
            if (w.size() == 4 && (w[2] == "set" || w[2] == "typematic") && hex_byte(w[3], a)) {
                const uint8_t got = w[2] == "set" ? k.set : k.typematic;
                if (got != a) fail(s, w[2] + " is " + hex(TwinaxMessage{TwinaxFrame{got, 0}}, false));
                return true;
            }
            if (w.size() == 5 && w[2] == "mode" && hex_byte(w[3], a) && hex_byte(w[4], b)) {
                if (k.modes[a] != b) fail(s, "key " + w[3] + " mode " + std::to_string(k.modes[a]));
                return true;
            }
            return fatal("expect keyboard set|typematic XX | mode CODE N");
        }
        if (what == "keys") {   // expect keys P... | none: the codes the last `keys` collected
            TwinaxMessage got;
            for (uint8_t k : keys_) got.push_back(TwinaxFrame{k, 0});
            std::string why2;
            if (w.size() == 3 && w[2] == "none") {
                if (!got.empty()) fail(s, "keys " + hex(got, false));
                return true;
            }
            if (got.empty() || !match(w, 2, got, false, why2)) fail(s, "keys " + hex(got, false) + " (" + why2 + ")");
            return true;
        }
        if (what == "level") {   // expect level new|same: response level against the response before
            if (w.size() != 3 || (w[2] != "new" && w[2] != "same")) return fatal("expect level new|same");
            if (!last_ || !prev_ || last_->empty() || prev_->empty()) {
                fail(s, "needs two responses");
                return true;
            }
            const bool changed = ((last_->front().data ^ prev_->front().data) & 1) != 0;
            if (changed != (w[2] == "new")) fail(s, std::string("level ") + (changed ? "changed" : "did not change"));
            return true;
        }
        if (what == "length") {   // expect length N: the last response has N frames
            if (w.size() != 3) return fatal("expect length N");
            const size_t n = last_ ? last_->size() : 0;
            if (n != std::stoul(w[2])) fail(s, "response has " + std::to_string(n) + " frames");
            return true;
        }
        if (what == "status") {
            if (!last_ || last_->empty()) {
                fail(s, "expected a status, got no response");
                return true;
            }
            TwinaxMessage first{last_->front()};
            if (!match(w, 2, first, false, why)) fail(s, "status " + hex(first, false) + " does not match");
            return true;
        }
        if (what == "busy-polls") {   // busy answers before the last settle ended: expect busy-polls MIN MAX
            if (w.size() != 4) return fatal("expect busy-polls MIN MAX");
            const unsigned lo = unsigned(std::stoul(w[2])), hi = unsigned(std::stoul(w[3]));
            if (busy_polls_ < lo || busy_polls_ > hi)
                fail(s, "busy for " + std::to_string(busy_polls_) + " polls, expected " + w[2] + "-" + w[3]);
            return true;
        }
        if (what == "silent-ms") {   // how long the last await waited: expect silent-ms MIN MAX
            if (w.size() != 4) return fatal("expect silent-ms MIN MAX");
            if (awaited_ms_ < std::stoul(w[2]) || awaited_ms_ > std::stoul(w[3]))
                fail(s, "silent for " + std::to_string(awaited_ms_) + " ms");
            return true;
        }
        if (what == "cursor") {
            if (w.size() != 4) return fatal("expect cursor ROW COL");
            const int r = std::stoi(w[2]), c = std::stoi(w[3]);
            screen_until(s, [&](const Screen& sc) {
                return sc.cursor_row == r && sc.cursor_col == c
                           ? std::string()
                           : "cursor at " + std::to_string(sc.cursor_row) + "," + std::to_string(sc.cursor_col);
            });
            return true;
        }
        if (what == "size") {
            if (w.size() != 4) return fatal("expect size ROWS COLS");
            const int r = std::stoi(w[2]), c = std::stoi(w[3]);
            screen_until(s, [&](const Screen& sc) {
                return sc.rows == r && sc.cols == c
                           ? std::string()
                           : "screen is " + std::to_string(sc.rows) + "x" + std::to_string(sc.cols);
            });
            return true;
        }
        if (what == "sound") {   // expect sound alarm|click|none: sound since the last sound check
            if (w.size() != 3) return fatal("expect sound alarm|click|none");
            const Station::Sound snd = st_.take_sound();
            const bool ok = w[2] == "alarm" ? snd.tones > 0 : w[2] == "click" ? snd.clicks > 0 : (snd.tones == 0 && snd.clicks == 0);
            if (!ok) fail(s, "sound: " + std::to_string(snd.tones) + " alarm(s), " + std::to_string(snd.clicks) + " click(s)");
            return true;
        }
        if (op_is_sound_reset(w)) return true;
        if (what == "cursor-shown") {   // expect cursor-shown yes|no
            if (w.size() != 3) return fatal("expect cursor-shown yes|no");
            const int want = w[2] == "yes" ? 1 : 0;
            screen_until(s, [&](const Screen& sc) {
                return sc.cursor_shown == want ? std::string() : std::string("cursor ") + (sc.cursor_shown == 1 ? "shown" : sc.cursor_shown == 0 ? "not shown" : "unknown");
            });
            return true;
        }
        if (what == "statuslook") {   // expect statuslook COL WORD...: how a status line cell is drawn
            if (w.size() < 4) return fatal("expect statuslook COL normal|reverse|underline|blink|colsep|hidden|COLOUR...");
            const size_t col = size_t(std::stoi(w[2]));
            std::vector<std::string> want(w.begin() + 3, w.end());
            if (want.size() == 1 && want[0] == "normal") want.clear();
            std::sort(want.begin(), want.end());
            screen_until(s, [&](const Screen& sc) -> std::string {
                if (col >= sc.status_attrs.size()) return "outside the status line";
                std::vector<std::string> got = cell_look(sc.status_attrs[col], sc.status_exts[col], colour_);
                std::sort(got.begin(), got.end());
                if (got == want) return std::string();
                std::string t = "status cell " + std::to_string(col) + " is";
                for (const std::string& x : got) t += " " + x;
                return got.empty() ? t + " normal" : t;
            });
            return true;
        }
        if (what == "statusline") {   // expect statusline COL P...: characters on the status line
            if (w.size() < 4) return fatal("expect statusline COL PATTERN...");
            const int c = std::stoi(w[2]);
            screen_until(s, [&](const Screen& sc) -> std::string {
                TwinaxMessage got;
                for (size_t i = 3; i < w.size(); ++i) {
                    const size_t idx = size_t(c) + i - 3;
                    if (idx >= sc.status.size()) return "outside the status line";
                    got.push_back(TwinaxFrame{sc.status[idx], 0});
                }
                std::string why2;
                return match(w, 3, got, false, why2) ? std::string() : "status line " + hex(got, false) + " (" + why2 + ")";
            });
            return true;
        }
        if (what == "look") {   // expect look ROW COL WORD...: how the cell is drawn
            if (w.size() < 5) return fatal("expect look ROW COL normal|reverse|high|underline|blink|colsep|hidden|COLOUR...");
            const int r = std::stoi(w[2]), c = std::stoi(w[3]);
            std::vector<std::string> want(w.begin() + 4, w.end());
            if (want.size() == 1 && want[0] == "normal") want.clear();
            std::sort(want.begin(), want.end());
            screen_until(s, [&](const Screen& sc) -> std::string {
                if (sc.attrs.empty()) return "this station does not draw cells";
                const size_t i = size_t(r * sc.cols + c);
                if (i >= sc.attrs.size()) return "cell outside the screen";
                std::vector<std::string> got = cell_look(sc.attrs[i], sc.exts[i], colour_);
                std::sort(got.begin(), got.end());
                if (got == want) return std::string();
                std::string t = "cell drawn";
                for (const std::string& g : got) t += " " + g;
                return got.empty() ? t + " normal" : t;
            });
            return true;
        }
        if (what == "chars") {   // expect chars ROW COL P P P ...
            if (w.size() < 5) return fatal("expect chars ROW COL PATTERN...");
            const int r = std::stoi(w[2]), c = std::stoi(w[3]);
            screen_until(s, [&](const Screen& sc) -> std::string {
                TwinaxMessage got;
                for (size_t i = 4; i < w.size(); ++i) {
                    const int idx = r * sc.cols + c + int(i - 4);
                    if (idx < 0 || size_t(idx) >= sc.chars.size()) return "cell outside the screen";
                    got.push_back(TwinaxFrame{sc.chars[size_t(idx)], 0});
                }
                std::string cell_why;
                return match(w, 4, got, false, cell_why) ? std::string() : "cells " + hex(got, false) + " (" + cell_why + ")";
            });
            return true;
        }
        return fatal("unknown expectation '" + what + "'");
    }

    // The screen follows the buffer within a refresh time: a screen
    // expectation holds if it is met within kRefreshMs of the step before,
    // the controller polling (without acknowledging) meanwhile.
    static constexpr unsigned kRefreshMs = 500;
    void screen_until(const Step& s, const std::function<std::string(const Screen&)>& check) {
        std::string why;
        for (unsigned t = 0;; t += 10) {
            why = check(st_.screen());
            if (why.empty() || t >= kRefreshMs) break;
            st_.idle(10);
            st_.transact(TwinaxMessage{TwinaxFrame{0x10, addr_}});
        }
        if (!why.empty()) fail(s, why);
    }

    // "expect sound-reset": forget the sound so far.
    bool op_is_sound_reset(const std::vector<std::string>& w) {
        if (w[1] != "sound-reset") return false;
        st_.take_sound();
        return true;
    }

    // Settings are applied on the reference by keying through its own setup
    // screens, as an operator would: Offline Setup (Setup held through
    // power-on) for the offline settings, Online Setup for the others.
    // The key sequences below were worked out on the reference and are
    // not part of the specification; another station applies a setting
    // its own way. Only the values the vectors need are known here.
    struct SetupVisit {
        bool offline = true;
        std::vector<uint8_t> path;   // keys after the menu (Enter is added)
        std::vector<uint8_t> keys;   // keys in the screen
    };
    static std::vector<uint8_t> codes(const std::string& list) {
        std::vector<uint8_t> v;
        std::istringstream in(list);
        std::string t;
        while (in >> t) v.push_back(uint8_t(std::stoul(t, nullptr, 16)));
        return v;
    }
    // One visit to Online Setup; `pause` lets time pass (polling, when the
    // station is on line).
    void online_visit(const SetupVisit& v, const std::function<void(unsigned)>& pause) {
        auto tap = [&](uint8_t c, unsigned ms) {
            st_.key(c, true);
            st_.key(c, false);
            pause(ms);
        };
        tap(0x01, 800);   // Setup: Online Setup
        size_t i = 0;
        for (; i < v.path.size() && v.path[i] == 0x6A; ++i) tap(0x6A, 200);
        tap(0x58, 800);   // Enter
        for (; i < v.path.size(); ++i) tap(v.path[i], 800);
        for (uint8_t c : v.keys) tap(c, 150);
        st_.idle(300);
        tap(0x17, 1500);   // F3: save and exit
        tap(0x17, 1500);   // F3: leave Online Setup
    }
    void poll_for(unsigned ms) {
        for (unsigned t = 0; t < ms; t += 25) {
            st_.idle(25);
            st_.transact(TwinaxMessage{TwinaxFrame{0x10, addr_}});
        }
    }
    bool plan_settings(std::vector<SetupVisit>& visits, std::string& error) {
        return plan_settings(settings_, visits, error);
    }
    bool plan_settings(const std::map<std::string, std::string>& settings, std::vector<SetupVisit>& visits, std::string& error) {
        std::map<std::string, std::string> rest = settings;
        auto take = [&](const std::string& n) {
            auto it = rest.find(n);
            if (it == rest.end()) return std::string();
            std::string v = it->second;
            rest.erase(it);
            return v;
        };
        // Terminal mode and its addresses are one screen; only these
        // combinations are known (the first display address stays 0).
        const std::string mode = take("terminal-mode"), a2 = take("display-address-2"), pa = take("printer-address");
        const std::string a1 = take("display-address-1");
        if (!a1.empty() && a1 != "0") return error = "the runner only knows display-address-1 0", false;
        if (!mode.empty() && mode != "one-display") {
            const std::string key = mode + "/" + a2 + "/" + pa;
            static const std::map<std::string, std::string> known = {
                {"two-displays/1/", "6A 29 60 60 60 61 61 29"},
                {"display-printer//1", "60 29 60 60 60 29"},
                {"two-displays-printer/3/1", "60 6A 29 60 60 60 61 61 29 60 60 6A 29"},
            };
            auto it = known.find(key);
            if (it == known.end()) return error = "the runner cannot set terminal mode " + key + " on the reference", false;
            visits.push_back({true, {}, codes(it->second)});
        } else if (!a2.empty() || !pa.empty())
            return error = "an address needs its terminal mode", false;
        const std::string cs = take("character-set");
        if (cs == "multinational") visits.push_back({true, codes("3F 4F"), codes("6A 29")});
        else if (!cs.empty() && cs != "country") return error = "character-set country|multinational", false;
        const std::string csep = take("column-separator");   // offered on the colour unit only
        if (csep == "disable") visits.push_back({true, codes("3F 4F"), codes("60 6A 29")});
        else if (!csep.empty() && csep != "enable") return error = "column-separator enable|disable", false;
        const std::string c132 = take("column-132");
        if (c132 == "disable") visits.push_back({true, codes("3F 4F"), codes("60 60 60 29")});
        else if (!c132.empty() && c132 != "enable") return error = "column-132 enable|disable", false;
        const std::string serial = take("serial");
        if (!serial.empty()) {
            // Nine positions, one row each, choices 0-9 then A-Z; the cursor
            // keeps its column when it moves down.
            if (serial.size() != 9) return error = "serial takes nine characters, 0-9 or A-Z", false;
            std::vector<uint8_t> k;
            int col = 0;
            for (size_t i = 0; i < 9; ++i) {
                const char c = serial[i];
                const int want = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'Z' ? 10 + c - 'A' : -1;
                if (want < 0) return error = "serial takes nine characters, 0-9 or A-Z", false;
                if (i) k.push_back(0x60);
                for (; col < want; ++col) k.push_back(0x6A);
                for (; col > want; --col) k.push_back(0x61);
                k.push_back(0x29);
            }
            visits.push_back({true, codes("60"), k});
        }
        // Online settings; the path is the item of the Online Setup menu.
        const std::string rc = take("row-column");
        if (rc == "off") visits.push_back({false, {}, codes("60 60 60 6A 29")});
        else if (!rc.empty() && rc != "on") return error = "row-column on|off", false;
        const std::string ext = take("extended-display");
        if (&settings == &settings_ && !ext.empty() && ext != "off")
            return error = "extended-display is not kept over a power cycle: use change after start", false;
        if (!ext.empty() && ext != "off") {
            static const std::map<std::string, std::string> e = {{"ps", "6A 29"}, {"ecb1", "6A 6A 29"}, {"ecb2", "60 29"}};
            if (!e.count(ext)) return error = "extended-display off|ps|ecb1|ecb2", false;
            visits.push_back({false, codes("3F"), codes(e.at(ext))});
        }
        const std::string pk = take("print-key");
        if (pk == "system") visits.push_back({false, codes("6A 6A"), codes("60 60 60 60 60 6A 29")});
        else if (!pk.empty() && pk != "local") return error = "print-key local|system", false;
        const std::string lpi = take("lines-per-inch");
        if (!lpi.empty() && lpi != "6") {
            static const std::map<std::string, std::string> l = {{"3", "29"}, {"4", "6A 29"}, {"8", "6A 6A 6A 29"}};
            if (!l.count(lpi)) return error = "lines-per-inch 3|4|6|8", false;
            visits.push_back({false, codes("6A 6A"), codes(l.at(lpi))});
        }
        std::string rate = take("typematic-rate"), delay = take("typematic-delay");
        if (rate.empty()) rate = "normal";
        if (delay.empty()) delay = "normal";
        if (rate + "/" + delay != "normal/normal") {
            static const std::map<std::string, std::string> t = {
                {"normal/short", "60 60 60 29"},       {"normal/long", "60 60 60 6A 6A 29"},
                {"fast/short", "60 60 6A 29 60 61 61 29"}, {"fast/normal", "60 60 6A 29 60 61 29"},
                {"fast/long", "60 60 6A 29 60 29"},
            };
            if (!t.count(rate + "/" + delay)) return error = "typematic-rate normal|fast, typematic-delay short|normal|long", false;
            visits.push_back({false, codes("6A 6A 6A 6A"), codes(t.at(rate + "/" + delay))});
        }
        if (!rest.empty()) return error = "the runner cannot set " + rest.begin()->first + " on the reference", false;
        return true;
    }
    bool apply_settings(std::string& error) {
        std::vector<SetupVisit> visits;
        if (!plan_settings(visits, error)) return false;
        auto tap = [&](uint8_t c, unsigned ms) {
            st_.key(c, true);
            st_.key(c, false);
            st_.idle(ms);
        };
        if (!st_.power_on(0, error, 100)) return false;
        st_.key(0x01, true);   // Setup held through power-on: Offline Setup
        st_.idle(20000);
        st_.key(0x01, false);
        st_.idle(3000);
        for (const SetupVisit& v : visits) {
            if (!v.offline) continue;
            const bool serial = !v.path.empty() && v.path[0] == 0x60;
            if (serial) tap(0x60, 300);
            tap(0x58, 1500);   // Enter
            for (size_t i = serial ? 1 : 0; i < v.path.size(); ++i) tap(v.path[i], 1500);
            for (uint8_t c : v.keys) tap(c, 150);
            st_.idle(300);
            tap(0x17, 3000);   // F3: save, back to the menu
        }
        tap(0x17, 3000);   // F3: leave Offline Setup; the station restarts
        bool online = false;
        for (const SetupVisit& v : visits) online |= !v.offline;
        if (online) {
            st_.idle(15000);
            for (const SetupVisit& v : visits)
                if (!v.offline) online_visit(v, [&](unsigned ms) { st_.idle(ms); });
        }
        note("settings applied through the reference's setup");
        return true;
    }

    bool fatal(const std::string& what) {
        fatal_ = what;
        return false;
    }

    Station& st_;
    Outcome& out_;
    bool colour_;
    uint8_t addr_ = 0;
    std::optional<TwinaxMessage> last_, prev_;
    unsigned busy_polls_ = 0;
    std::vector<uint8_t> keys_;
    std::vector<uint8_t> printed_;
    std::map<std::string, std::string> settings_;
    bool started_ = false;
    bool have_level_ = false, key_level_ = false;
    unsigned awaited_ms_ = 0;
    std::string fatal_;
};

bool has(const std::vector<std::string>& v, const std::string& s) {
    for (const std::string& x : v)
        if (x == s) return true;
    return false;
}

void usage() {
    std::fprintf(stderr,
                 "usage: em34xx_station_vectors [--station 3487|fake|both] [--rom-dir DIR] [--nvram FILE]\n"
                 "                              [--variant ID] [--keyboard 122|enhanced] [--report FILE] [--verbose]\n"
                 "                              VECTOR|DIR...\n");
}

} // namespace

int main(int argc, char** argv) {
    std::string which = "both", rom_dir = "roms", nvram, variant, keyboard, report;
    bool verbose = false;
    std::vector<std::string> inputs;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--station") which = next();
        else if (a == "--rom-dir") rom_dir = next();
        else if (a == "--nvram") nvram = next();
        else if (a == "--variant") variant = next();
        else if (a == "--keyboard") keyboard = next();
        else if (a == "--report") report = next();
        else if (a == "--verbose" || a == "-v") verbose = true;
        else if (a == "--help" || a == "-h") return usage(), 0;
        else inputs.push_back(a);
    }
    if (inputs.empty()) return usage(), 2;
    log_set_level("*", LogLevel::Error);

    std::vector<std::string> files;
    for (const std::string& in : inputs) {
        if (fs::is_directory(in)) {
            for (const auto& e : fs::recursive_directory_iterator(in))
                if (e.path().extension() == ".vec") files.push_back(e.path().string());
        } else {
            files.push_back(in);
        }
    }
    std::sort(files.begin(), files.end());

    std::vector<std::string> stations;
    if (which == "both" || which == "3487") stations.push_back("3487");
    if (which == "both" || which == "fake") stations.push_back("fake");

    struct Row {
        Vector v;
        std::map<std::string, Outcome> by;
    };
    std::vector<Row> rows;
    int failures = 0;
    for (const std::string& f : files) {
        Row row;
        std::string error;
        if (!load_vector(f, row.v, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 2;
        }
        for (const std::string& name : stations) {
            Outcome& o = row.by[name];
            if (has(row.v.skip, name)) {
                o.skipped = true;
                continue;
            }
            std::unique_ptr<Station> st;
            if (name == "3487") st = std::make_unique<Emulated3487>(rom_dir, nvram, row.v.variant.empty() ? variant : row.v.variant, keyboard, row.v.layout);
            else st = std::make_unique<Fake>();
            const std::string var = row.v.variant.empty() ? variant : row.v.variant;
            Player(*st, o, var.find("HC") != std::string::npos).play(row.v);
            if (!o.pass && name == "3487") ++failures;
            std::printf("%-5s %-4s %s\n", name.c_str(), o.pass ? "pass" : "FAIL", row.v.id.c_str());
            for (const std::string& why : o.failures) std::printf("        %s\n", why.c_str());
            if (verbose || (!o.pass && name == "3487"))
                for (const std::string& l : o.log) std::printf("        | %s\n", l.c_str());
            std::fflush(stdout);
        }
        rows.push_back(std::move(row));
    }

    if (!report.empty()) {
        std::ofstream out(report);
        out << "# FakeStation against the 3487 (54G0010)\n\n"
               "Generated by `em34xx_station_vectors --report`; do not edit by hand.\n"
               "Each vector was played against the emulated 3487 (the reference) and\n"
               "against FakeStation (tests/fake_station.*). Listed: every vector where\n"
               "FakeStation does not behave as the 3487.\n\n";
        unsigned total = 0, differ = 0;
        std::ostringstream body;
        for (const Row& r : rows) {
            auto ref = r.by.find("3487");
            auto fk = r.by.find("fake");
            if (ref == r.by.end() || fk == r.by.end() || fk->second.skipped) continue;
            ++total;
            if (fk->second.pass) continue;
            ++differ;
            body << "## " << r.v.id << "\n\n" << r.v.title << " (" << r.v.file.substr(r.v.file.rfind('/') + 1)
                 << "; covers";
            for (const std::string& c : r.v.covers) body << " " << c;
            body << ")\n\n";
            if (!ref->second.pass) body << "The 3487 fails this vector too: the vector is not settled.\n\n";
            for (const std::string& why : fk->second.failures) body << "- " << why << "\n";
            body << "\n";
        }
        out << differ << " of " << total << " vectors differ.\n\n" << body.str();
    }
    return failures ? 1 : 0;
}
