// SPDX-License-Identifier: GPL-3.0-or-later
// Auto sign-on: the DES password substitute of RFC 2877 section 5.
//
// The server offers an 8-byte random seed in a NEW-ENVIRON request
// (USERVAR "IBMRSEED<seed>"). The client answers with the user profile, its
// own 8-byte seed and an 8-byte substitute computed from the password, the
// profile and both seeds, so the password itself never crosses the wire.
// The DES here is written from FIPS 46 and used for nothing else.
//
// Not implemented: the SHA-1 substitute newer hosts ask for at password
// level 2 and up (RFC 4777), and clear-text passwords (RFC 2877 allows
// them with an empty client seed; we never send one).
#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace em34xx {
namespace tn5250 {

using DesBlock = std::array<uint8_t, 8>;

// One DES block, electronic codebook.
DesBlock des_encrypt(const DesBlock& key, const DesBlock& plain);

// Upper-case EBCDIC of a profile name or password: A-Z, 0-9, # $ _ @
// (RFC 2877 section 4), 1 to 10 characters. False for anything else.
bool signon_ebcdic(const std::string& ascii, std::string& out);

// RFC 2877 sections 5.1 and 5.2. `user` and `password` are ASCII; false if
// either is not a valid name (see signon_ebcdic).
bool password_substitute(const std::string& user, const std::string& password, const DesBlock& server_seed,
                         const DesBlock& client_seed, DesBlock& out);

} // namespace tn5250
} // namespace em34xx
