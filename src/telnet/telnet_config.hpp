// SPDX-License-Identifier: GPL-3.0-or-later
// Configuration of a telnet session: endpoint, TLS and the client's
// self-description (terminal type, device name, NEW-ENVIRON variables).
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace em34xx {

// How the TLS transport checks the server certificate (see docs/tn5250.md).
enum class TlsVerify {
    System,   // chain to the host's certificate store (+ ca_file) and hostname
    None,     // accept any certificate; its fingerprint is logged
};

const char* tls_verify_name(TlsVerify v);
// "system" (also "default", "on", "true") or "none" (also "insecure",
// "off", "false").
bool parse_tls_verify(const std::string& text, TlsVerify& out);

// Protocol version bounds for TLS. Any: no bound (only valid as a maximum).
enum class TlsVersion { Any = 0, Ssl3, Tls1_0, Tls1_1, Tls1_2, Tls1_3 };

// "ssl3", "1.0", "1.1", "1.2", "1.3" ("any" for Any).
const char* tls_version_name(TlsVersion v);
// Accepts those names, also with a "tls"/"tlsv" prefix ("TLSv1.2",
// "tls1.0"), and "sslv3"; "any" or "" give Any.
bool parse_tls_version(const std::string& text, TlsVersion& out);

// The settings one telnet session starts from: the server and how to reach
// it (TLS), and what the client says about itself in the negotiation.
// Every session kind uses it: TN5250 display and printer, TN3270. It is
// read from the configuration's [tn5250] section and --tn5250-* options,
// whose names predate the 3270 sessions and stay for compatibility.
struct TelnetConfig {
    std::string host;                    // empty = not configured
    uint16_t port = 23;
    std::string device_name;             // DEVNAME; empty lets the host choose
    std::string terminal_type;           // RFC 1091 type; empty = the session's default
                                         // (TN5250: station_terminal_type)
    bool tls = false;                    // TLS from the first byte (port 992 by convention)
    TlsVerify tls_verify = TlsVerify::System;
    // SHA-256 fingerprint of the server's leaf certificate. When set it
    // decides alone: a match is accepted even if the chain does not verify,
    // a mismatch is refused even if it does.
    std::string tls_cert_sha256;
    std::string ca_file;                 // extra trust anchors (PEM), on top of the system store
    // Protocol versions. 1.2 and newer by default; old IBM i / OS/400
    // hosts may need 1.0 or 1.1 (some only SSLv3).
    TlsVersion tls_min_version = TlsVersion::Tls1_2;
    TlsVersion tls_max_version = TlsVersion::Any;
    // Experimental: claim 5250 text support (WP mode, OfficeVision/400) in
    // the Query Reply and accept its structured fields (docs/tn5250.md,
    // "Text support"). Incomplete; off by default and never saved.
    bool text_support = false;
    std::string codepage = "37";         // EBCDIC CCSID used for translation
    std::map<std::string, std::string> env;  // extra RFC 2877 NEW-ENVIRON variables

    bool configured() const { return !host.empty(); }
    // Returns an empty string when valid, otherwise a description.
    std::string validate() const;
    std::string describe() const;
};

} // namespace em34xx
