// SPDX-License-Identifier: GPL-3.0-or-later
#include "tn5250/signon.hpp"

namespace em34xx {
namespace tn5250 {

namespace {

// FIPS 46 tables; bit numbers count from 1 at the most significant bit.
const uint8_t kIp[64] = {58, 50, 42, 34, 26, 18, 10, 2, 60, 52, 44, 36, 28, 20, 12, 4,
                         62, 54, 46, 38, 30, 22, 14, 6, 64, 56, 48, 40, 32, 24, 16, 8,
                         57, 49, 41, 33, 25, 17, 9,  1, 59, 51, 43, 35, 27, 19, 11, 3,
                         61, 53, 45, 37, 29, 21, 13, 5, 63, 55, 47, 39, 31, 23, 15, 7};
const uint8_t kFp[64] = {40, 8, 48, 16, 56, 24, 64, 32, 39, 7, 47, 15, 55, 23, 63, 31,
                         38, 6, 46, 14, 54, 22, 62, 30, 37, 5, 45, 13, 53, 21, 61, 29,
                         36, 4, 44, 12, 52, 20, 60, 28, 35, 3, 43, 11, 51, 19, 59, 27,
                         34, 2, 42, 10, 50, 18, 58, 26, 33, 1, 41, 9,  49, 17, 57, 25};
const uint8_t kE[48] = {32, 1,  2,  3,  4,  5,  4,  5,  6,  7,  8,  9,  8,  9,  10, 11,
                        12, 13, 12, 13, 14, 15, 16, 17, 16, 17, 18, 19, 20, 21, 20, 21,
                        22, 23, 24, 25, 24, 25, 26, 27, 28, 29, 28, 29, 30, 31, 32, 1};
const uint8_t kP[32] = {16, 7, 20, 21, 29, 12, 28, 17, 1,  15, 23, 26, 5,  18, 31, 10,
                        2,  8, 24, 14, 32, 27, 3,  9,  19, 13, 30, 6,  22, 11, 4,  25};
const uint8_t kPc1[56] = {57, 49, 41, 33, 25, 17, 9,  1,  58, 50, 42, 34, 26, 18, 10, 2,  59, 51, 43,
                          35, 27, 19, 11, 3,  60, 52, 44, 36, 63, 55, 47, 39, 31, 23, 15, 7,  62, 54,
                          46, 38, 30, 22, 14, 6,  61, 53, 45, 37, 29, 21, 13, 5,  28, 20, 12, 4};
const uint8_t kPc2[48] = {14, 17, 11, 24, 1,  5,  3,  28, 15, 6,  21, 10, 23, 19, 12, 4,
                          26, 8,  16, 7,  27, 20, 13, 2,  41, 52, 31, 37, 47, 55, 30, 40,
                          51, 45, 33, 48, 44, 49, 39, 56, 34, 53, 46, 42, 50, 36, 29, 32};
const uint8_t kShifts[16] = {1, 1, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 1};
const uint8_t kS[8][64] = {
    {14, 4,  13, 1, 2,  15, 11, 8,  3,  10, 6,  12, 5,  9,  0, 7,  0,  15, 7,  4,  14, 2,
     13, 1,  10, 6, 12, 11, 9,  5,  3,  8,  4,  1,  14, 8,  13, 6, 2,  11, 15, 12, 9,  7,
     3,  10, 5,  0, 15, 12, 8,  2,  4,  9,  1,  7,  5,  11, 3,  14, 10, 0,  6,  13},
    {15, 1,  8,  14, 6,  11, 3,  4,  9,  7, 2,  13, 12, 0, 5,  10, 3,  13, 4,  7, 15, 2,
     8,  14, 12, 0,  1,  10, 6,  9,  11, 5, 0,  14, 7,  11, 10, 4,  13, 1,  5,  8, 12, 6,
     9,  3,  2,  15, 13, 8,  10, 1,  3,  15, 4, 2,  11, 6,  7,  12, 0,  5,  14, 9},
    {10, 0, 9,  14, 6,  3,  15, 5,  1,  13, 12, 7,  11, 4,  2,  8,  13, 7,  0,  9, 3,  4,
     6,  10, 2, 8,  5,  14, 12, 11, 15, 1,  13, 6,  4,  9,  8,  15, 3,  0,  11, 1, 2,  12,
     5,  10, 14, 7, 1,  10, 13, 0,  6,  9,  8,  7,  4,  15, 14, 3,  11, 5,  2,  12},
    {7,  13, 14, 3, 0,  6,  9,  10, 1,  2, 8,  5,  11, 12, 4,  15, 13, 8,  11, 5,  6, 15,
     0,  3,  4,  7, 2,  12, 1,  10, 14, 9, 10, 6,  9,  0,  12, 11, 7,  13, 15, 1,  3, 14,
     5,  2,  8,  4, 3,  15, 0,  6,  10, 1, 13, 8,  9,  4,  5,  11, 12, 7,  2,  14},
    {2,  12, 4, 1,  7,  10, 11, 6,  8,  5,  3,  15, 13, 0,  14, 9,  14, 11, 2,  12, 4, 7,
     13, 1,  5, 0,  15, 10, 3,  9,  8,  6,  4,  2,  1,  11, 10, 13, 7,  8,  15, 9,  12, 5,
     6,  3,  0, 14, 11, 8,  12, 7,  1,  14, 2,  13, 6,  15, 0,  9,  10, 4,  5,  3},
    {12, 1,  10, 15, 9, 2,  6,  8,  0,  13, 3,  4,  14, 7,  5,  11, 10, 15, 4,  2,  7, 12,
     9,  5,  6,  1,  13, 14, 0, 11, 3,  8,  9,  14, 15, 5,  2,  8,  12, 3,  7,  0,  4, 10,
     1,  13, 11, 6,  4,  3,  2, 12, 9,  5,  15, 10, 11, 14, 1,  7,  6,  0,  8,  13},
    {4,  11, 2,  14, 15, 0, 8,  13, 3,  12, 9,  7,  5,  10, 6,  1,  13, 0,  11, 7, 4,  9,
     1,  10, 14, 3,  5,  12, 2, 15, 8,  6,  1,  4,  11, 13, 12, 3,  7,  14, 10, 15, 6, 8,
     0,  5,  9,  2,  6,  11, 13, 8, 1,  4,  10, 7,  9,  5,  0,  15, 14, 2,  3,  12},
    {13, 2,  8, 4,  6,  15, 11, 1,  10, 9,  3,  14, 5,  0,  12, 7,  1,  15, 13, 8,  10, 3,
     7,  4,  12, 5, 6,  11, 0,  14, 9,  2,  7,  11, 4,  1,  9,  12, 14, 2,  0,  6,  10, 13,
     15, 3,  5,  8, 2,  1,  14, 7,  4,  10, 8,  13, 15, 12, 9,  0,  3,  5,  6,  11},
};

// Bits of `in` (an `in_bits`-wide value) picked by a 1-based table.
uint64_t permute(uint64_t in, const uint8_t* table, int n, int in_bits) {
    uint64_t out = 0;
    for (int k = 0; k < n; ++k) out = (out << 1) | ((in >> (in_bits - table[k])) & 1);
    return out;
}

uint64_t load(const DesBlock& b) {
    uint64_t v = 0;
    for (uint8_t x : b) v = (v << 8) | x;
    return v;
}

DesBlock store(uint64_t v) {
    DesBlock b;
    for (int k = 7; k >= 0; --k) {
        b[size_t(k)] = uint8_t(v);
        v >>= 8;
    }
    return b;
}

uint32_t feistel(uint32_t r, uint64_t subkey) {
    const uint64_t x = permute(r, kE, 48, 32) ^ subkey;
    uint32_t out = 0;
    for (int box = 0; box < 8; ++box) {
        const unsigned six = unsigned(x >> (42 - 6 * box)) & 0x3F;
        const unsigned row = ((six >> 4) & 2) | (six & 1);
        const unsigned col = (six >> 1) & 0x0F;
        out = (out << 4) | kS[box][row * 16 + col];
    }
    return uint32_t(permute(out, kP, 32, 32));
}

DesBlock xor_blocks(const DesBlock& a, const DesBlock& b) {
    DesBlock r;
    for (size_t k = 0; k < 8; ++k) r[k] = uint8_t(a[k] ^ b[k]);
    return r;
}

// Steps 1 to 4 of RFC 2877 section 5.1 for up to 8 password characters.
DesBlock password_token(const std::string& password_ebcdic, const DesBlock& user_folded) {
    DesBlock key;
    key.fill(0x40);
    for (size_t k = 0; k < password_ebcdic.size() && k < 8; ++k) key[k] = uint8_t(password_ebcdic[k]);
    for (uint8_t& b : key) b ^= 0x55;
    for (size_t k = 0; k < 8; ++k) key[k] = uint8_t((key[k] << 1) | (k < 7 ? key[k + 1] >> 7 : 0));
    return des_encrypt(key, user_folded);
}

} // namespace

DesBlock des_encrypt(const DesBlock& key, const DesBlock& plain) {
    uint64_t cd = permute(load(key), kPc1, 56, 64);
    uint32_t c = uint32_t(cd >> 28) & 0x0FFFFFFF, d = uint32_t(cd) & 0x0FFFFFFF;
    uint64_t subkeys[16];
    for (int round = 0; round < 16; ++round) {
        const int s = kShifts[round];
        c = ((c << s) | (c >> (28 - s))) & 0x0FFFFFFF;
        d = ((d << s) | (d >> (28 - s))) & 0x0FFFFFFF;
        subkeys[round] = permute((uint64_t(c) << 28) | d, kPc2, 48, 56);
    }
    const uint64_t ip = permute(load(plain), kIp, 64, 64);
    uint32_t l = uint32_t(ip >> 32), r = uint32_t(ip);
    for (int round = 0; round < 16; ++round) {
        const uint32_t next = l ^ feistel(r, subkeys[round]);
        l = r;
        r = next;
    }
    return store(permute((uint64_t(r) << 32) | l, kFp, 64, 64));
}

bool signon_ebcdic(const std::string& ascii, std::string& out) {
    out.clear();
    if (ascii.empty() || ascii.size() > 10) return false;
    for (char ch : ascii) {
        if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
        uint8_t e;
        if (ch >= '0' && ch <= '9') e = uint8_t(0xF0 + (ch - '0'));
        else if (ch >= 'A' && ch <= 'I') e = uint8_t(0xC1 + (ch - 'A'));
        else if (ch >= 'J' && ch <= 'R') e = uint8_t(0xD1 + (ch - 'J'));
        else if (ch >= 'S' && ch <= 'Z') e = uint8_t(0xE2 + (ch - 'S'));
        else if (ch == '#') e = 0x7B;
        else if (ch == '$') e = 0x5B;
        else if (ch == '@') e = 0x7C;
        else if (ch == '_') e = 0x6D;
        else return false;
        out.push_back(char(e));
    }
    return true;
}

bool password_substitute(const std::string& user, const std::string& password, const DesBlock& server_seed,
                         const DesBlock& client_seed, DesBlock& out) {
    std::string id, pw;
    if (!signon_ebcdic(user, id) || !signon_ebcdic(password, pw)) return false;

    // Step 4's data: the profile in 8 bytes; bytes 9 and 10 fold into the
    // top two bits of bytes 1 to 8, two bits each.
    std::string id10 = id;
    id10.resize(10, char(0x40));
    DesBlock folded;
    for (size_t k = 0; k < 8; ++k) folded[k] = uint8_t(id10[k]);
    if (id.size() > 8) {
        for (size_t k = 0; k < 8; ++k) {
            const uint8_t src = uint8_t(id10[8 + k / 4]);
            folded[k] ^= uint8_t(((src >> (6 - 2 * (k % 4))) & 0x03) << 6);
        }
    }

    DesBlock token = password_token(pw, folded);
    if (pw.size() > 8) token = xor_blocks(token, password_token(pw.substr(8), folded));   // section 5.2

    // Steps 5 to 7: PWSEQs is always 1 on telnet (section 5.3).
    const uint64_t seq = 1;
    const DesBlock rdr_seq = store(load(server_seed) + seq);
    std::string id16 = id;
    id16.resize(16, char(0x40));
    DesBlock id_hi, id_lo;
    for (size_t k = 0; k < 8; ++k) {
        id_hi[k] = uint8_t(id16[k]);
        id_lo[k] = uint8_t(id16[8 + k]);
    }
    const DesBlock data[5] = {rdr_seq, client_seed, xor_blocks(id_hi, rdr_seq), xor_blocks(id_lo, rdr_seq),
                              store(seq)};
    DesBlock chain{};   // CBC, zero IV; the substitute is the last block
    for (const DesBlock& block : data) chain = des_encrypt(token, xor_blocks(chain, block));
    out = chain;
    return true;
}

} // namespace tn5250
} // namespace em34xx
