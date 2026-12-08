// SPDX-License-Identifier: GPL-3.0-or-later
// Client-side telnet layer for TN5250.
//
// Pure state machine: bytes from the server go in, negotiation replies and
// complete (unescaped) logical records come out. No sockets, so the
// negotiation can be tested from transcripts.
//
// Options (RFC 855 option negotiation, answered without loops as RFC 854
// requires: we only reply when an option's state changes):
//   BINARY (RFC 856), END-OF-RECORD (RFC 885)    accepted in both directions
//   TERMINAL-TYPE (RFC 1091)                     WILL; answers SEND with IS <type>
//   NEW-ENVIRON (RFC 1572, IBM usage RFC 4777)   WILL; answers SEND with IS
//   TIMING-MARK (RFC 860)                        DO is answered WILL, stateless
//   anything else                                refused (WONT / DONT)
//
// NEW-ENVIRON: we send only what the configuration provides (DEVNAME when
// configured, KBDTYPE/CODEPAGE/CHARSET, and explicit extras).
//
// Auto sign-on (RFC 2877 section 5): with a user and password configured, a
// request that carries the server's seed (USERVAR "IBMRSEED<seed>") is
// answered with VAR USER, USERVAR IBMRSEED (our seed) and USERVAR IBMSUBSPW
// (the DES password substitute, signon.hpp). The password itself is never
// sent: without a server seed there is no sign-on, and the clear-text form
// the RFC also allows is not implemented.
//
// Device name collision (RFC 2877 section 6): a server that cannot use the
// DEVNAME asks for it again, alone. We do not invent another name [design:
// the configured name is the station's identity on the host]; we repeat it,
// which by that section makes the server disconnect, and
// device_name_refused() lets the session say why.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace em34xx {
namespace tn5250 {

namespace telnet {
constexpr uint8_t IAC = 255, DONT = 254, DO = 253, WONT = 252, WILL = 251, SB = 250, GA = 249,
                  EL = 248, EC = 247, AYT = 246, AO = 245, IP = 244, BRK = 243, DM = 242, NOP = 241,
                  SE = 240, EOR = 239;
constexpr uint8_t OPT_BINARY = 0, OPT_ECHO = 1, OPT_SGA = 3, OPT_TIMING_MARK = 6, OPT_TTYPE = 24,
                  OPT_EOR = 25, OPT_NAWS = 31, OPT_NEW_ENVIRON = 39;
// TERMINAL-TYPE and NEW-ENVIRON subcommands.
constexpr uint8_t TT_IS = 0, TT_SEND = 1;
constexpr uint8_t ENV_IS = 0, ENV_SEND = 1, ENV_INFO = 2;
constexpr uint8_t ENV_VAR = 0, ENV_VALUE = 1, ENV_ESC = 2, ENV_USERVAR = 3;
const char* option_name(uint8_t opt);
} // namespace telnet

struct EnvVariable {
    std::string name;
    std::vector<uint8_t> value;
    bool user = true;   // USERVAR (true) or VAR (false)
};

struct TelnetSettings {
    std::string terminal_type = "IBM-3477-FC";
    std::vector<EnvVariable> environment;
    // Auto sign-on; both empty = none. ASCII, checked by Tn5250Config.
    std::string user;
    std::string password;
    // The client seed for the password substitute. All zero (the default)
    // means a fresh random one per request; tests set it.
    std::array<uint8_t, 8> client_seed{};
};

class TelnetCodec {
public:
    // Most a record or a subnegotiation may hold while being assembled. A
    // logical record's length field is 16 bits; the requests we answer are
    // tens of bytes.
    static constexpr size_t kMaxRecord = 0xFFFF + 1024;
    static constexpr size_t kMaxSubnegotiation = 4096;

    explicit TelnetCodec(TelnetSettings settings);

    // Process bytes from the server. Negotiation replies are appended to
    // `reply`; complete logical records (unescaped) to `records`. A record
    // or subnegotiation that outgrows its limit fails the codec: it drops
    // what it holds, ignores further input, and the caller should close.
    void receive(const uint8_t* data, size_t len, std::vector<uint8_t>& reply,
                 std::vector<std::vector<uint8_t>>& records);

    // Escape a logical record (IAC doubling) and terminate it with IAC EOR.
    static std::vector<uint8_t> frame(const std::vector<uint8_t>& record);

    // BINARY and EOR agreed both ways and the terminal type sent.
    bool transparent() const;
    bool local_enabled(uint8_t opt) const { return local_[opt]; }
    bool remote_enabled(uint8_t opt) const { return remote_[opt]; }
    bool terminal_type_sent() const { return ttype_sent_; }
    bool failed() const { return !error_.empty(); }
    const std::string& error() const { return error_; }
    // Server seed from an IBMRSEED request, empty if none was seen.
    const std::vector<uint8_t>& server_seed() const { return server_seed_; }
    // The server asked for DEVNAME alone after we had sent it: the device is
    // in use or not acceptable (RFC 2877 section 6). We have one name, send
    // it again, and the server then closes the connection.
    bool device_name_refused() const { return devname_refused_; }
    // A password substitute went out (the host decides whether it is good:
    // a refused one just gets the sign-on display).
    bool signon_sent() const { return signon_sent_; }

    // Human-readable negotiation log ("recv DO TERMINAL-TYPE", ...).
    const std::vector<std::string>& log() const { return log_; }
    std::vector<std::string> take_log();

private:
    enum class State { Data, Iac, Will, Wont, Do, Dont, Sb, SbIac };

    void handle_command(uint8_t cmd, uint8_t opt, std::vector<uint8_t>& reply);
    void handle_subnegotiation(std::vector<uint8_t>& reply);
    void answer_environ(const std::vector<uint8_t>& request, std::vector<uint8_t>& reply);
    void send_cmd(std::vector<uint8_t>& reply, uint8_t cmd, uint8_t opt);
    void note(const std::string& line) { log_.push_back(line); }
    void fail(const std::string& why);

    TelnetSettings settings_;
    State state_ = State::Data;
    std::vector<uint8_t> current_;     // record being assembled
    std::vector<uint8_t> sb_;          // subnegotiation being assembled
    bool local_[256] = {};
    bool remote_[256] = {};
    bool ttype_sent_ = false;
    bool devname_sent_ = false;
    bool devname_refused_ = false;
    bool signon_sent_ = false;
    std::vector<uint8_t> server_seed_;
    std::vector<std::string> log_;
    std::string error_;
};

} // namespace tn5250
} // namespace em34xx
