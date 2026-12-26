/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Freestanding WPA2-PSK (AKM 2 HMAC-SHA1 & AKM 6 AES-128-CMAC) 4-way & group rekey handshake */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "core/WifiSha256.h"

namespace sm8750wifi {

namespace wpa2detail {

inline void wipe(void *p, size_t n) {
    volatile uint8_t *v = static_cast<volatile uint8_t *>(p);
    while (n--) *v++ = 0;
}

inline bool ctMemEq(const uint8_t *a, const uint8_t *b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i) d |= uint8_t(a[i] ^ b[i]);
    return d == 0;
}

inline uint16_t be16(const uint8_t *p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
inline uint32_t be32(const uint8_t *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
inline void putBe16(uint8_t *p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
inline void putBe32(uint8_t *p, uint32_t v) {
    p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
}
inline uint64_t le64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
inline uint64_t le48(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 5; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
inline uint32_t rol32(uint32_t x, unsigned n) { return (x << n) | (x >> (32u - n)); }

/* ---------------- SHA-1 (FIPS 180-4) ---------------- */
struct Sha1 {
    uint32_t h[5] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u };
    uint64_t total = 0;
    uint8_t buf[64] = {};
    uint32_t fill = 0;
};

inline void sha1Block(Sha1 &s, const uint8_t b[64]) {
    uint32_t w[80];
    for (unsigned i = 0; i < 16; ++i) w[i] = be32(b + 4 * i);
    for (unsigned i = 16; i < 80; ++i) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = s.h[0], bb = s.h[1], c = s.h[2], d = s.h[3], e = s.h[4];
    for (unsigned i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20)      { f = (bb & c) | ((~bb) & d); k = 0x5a827999u; }
        else if (i < 40) { f = bb ^ c ^ d;             k = 0x6ed9eba1u; }
        else if (i < 60) { f = (bb & c) | (bb & d) | (c & d); k = 0x8f1bbcdcu; }
        else             { f = bb ^ c ^ d;             k = 0xca62c1d6u; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(bb, 30); bb = a; a = t;
    }
    s.h[0] += a; s.h[1] += bb; s.h[2] += c; s.h[3] += d; s.h[4] += e;
}

inline void sha1Update(Sha1 &s, const uint8_t *data, size_t len) {
    s.total += len;
    while (len) {
        if (!s.fill && len >= 64) { sha1Block(s, data); data += 64; len -= 64; continue; }
        size_t take = 64 - s.fill;
        if (take > len) take = len;
        for (size_t i = 0; i < take; ++i) s.buf[s.fill + i] = data[i];
        s.fill += uint32_t(take); data += take; len -= take;
        if (s.fill == 64) { sha1Block(s, s.buf); s.fill = 0; }
    }
}

inline void sha1Final(Sha1 &s, uint8_t out[20]) {
    uint64_t bits = s.total * 8ull;
    uint8_t pad = 0x80u;
    sha1Update(s, &pad, 1);
    pad = 0;
    while (s.fill != 56) sha1Update(s, &pad, 1);
    uint8_t lenBytes[8];
    putBe32(lenBytes, uint32_t(bits >> 32));
    putBe32(lenBytes + 4, uint32_t(bits));
    sha1Update(s, lenBytes, 8);
    for (unsigned i = 0; i < 5; ++i) putBe32(out + 4 * i, s.h[i]);
}

inline void hmacSha1(const uint8_t *key, size_t keyLen, const uint8_t *msg, size_t msgLen, uint8_t out[20]) {
    uint8_t k[64] = {}, ipad[64], opad[64], inner[20];
    if (keyLen > 64) {
        Sha1 s; sha1Update(s, key, keyLen); sha1Final(s, k);
    } else {
        for (size_t i = 0; i < keyLen; ++i) k[i] = key[i];
    }
    for (unsigned i = 0; i < 64; ++i) { ipad[i] = uint8_t(k[i] ^ 0x36u); opad[i] = uint8_t(k[i] ^ 0x5cu); }
    Sha1 si; sha1Update(si, ipad, 64); sha1Update(si, msg, msgLen); sha1Final(si, inner);
    Sha1 so; sha1Update(so, opad, 64); sha1Update(so, inner, 20); sha1Final(so, out);
    wipe(k, sizeof(k)); wipe(ipad, sizeof(ipad)); wipe(opad, sizeof(opad)); wipe(inner, sizeof(inner));
}

inline void hmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *msg, size_t msgLen, uint8_t out[32]) {
    uint8_t k[64] = {}, ipad[64], opad[64], inner[32];
    if (keyLen > 64) {
        Sha256 s; sha256Update(s, key, keyLen); sha256Final(s, k);
    } else {
        for (size_t i = 0; i < keyLen; ++i) k[i] = key[i];
    }
    for (unsigned i = 0; i < 64; ++i) { ipad[i] = uint8_t(k[i] ^ 0x36u); opad[i] = uint8_t(k[i] ^ 0x5cu); }
    Sha256 si; sha256Update(si, ipad, 64); sha256Update(si, msg, msgLen); sha256Final(si, inner);
    Sha256 so; sha256Update(so, opad, 64); sha256Update(so, inner, 32); sha256Final(so, out);
    wipe(k, sizeof(k)); wipe(ipad, sizeof(ipad)); wipe(opad, sizeof(opad)); wipe(inner, sizeof(inner));
}

inline void pbkdf2Sha1(const uint8_t *pass, size_t passLen, const uint8_t *salt, size_t saltLen,
                       uint32_t iterations, uint8_t *out, size_t outLen) {
    uint8_t saltBlk[40], u[20], t[20];
    if (saltLen > 36) saltLen = 36;
    for (size_t i = 0; i < saltLen; ++i) saltBlk[i] = salt[i];
    size_t done = 0;
    for (uint32_t blk = 1; done < outLen; ++blk) {
        putBe32(saltBlk + saltLen, blk);
        hmacSha1(pass, passLen, saltBlk, saltLen + 4, u);
        for (unsigned j = 0; j < 20; ++j) t[j] = u[j];
        for (uint32_t it = 1; it < iterations; ++it) {
            hmacSha1(pass, passLen, u, 20, u);
            for (unsigned j = 0; j < 20; ++j) t[j] ^= u[j];
        }
        size_t take = outLen - done < 20 ? outLen - done : 20;
        for (size_t j = 0; j < take; ++j) out[done + j] = t[j];
        done += take;
    }
    wipe(saltBlk, sizeof(saltBlk)); wipe(u, sizeof(u)); wipe(t, sizeof(t));
}

inline void prfSha1(const uint8_t *key, size_t keyLen, const char *label, const uint8_t *data, size_t dataLen,
                    uint8_t *out, size_t outLen) {
    size_t labelLen = 0;
    while (label[labelLen]) ++labelLen;
    uint8_t buf[256], dig[20];
    size_t done = 0;
    for (uint8_t i = 0; done < outLen; ++i) {
        size_t n = 0;
        for (size_t k = 0; k < labelLen; ++k) buf[n++] = uint8_t(label[k]);
        buf[n++] = 0;
        for (size_t k = 0; k < dataLen; ++k) buf[n++] = data[k];
        buf[n++] = i;
        hmacSha1(key, keyLen, buf, n, dig);
        size_t take = outLen - done < 20 ? outLen - done : 20;
        for (size_t k = 0; k < take; ++k) out[done + k] = dig[k];
        done += take;
    }
    wipe(buf, sizeof(buf)); wipe(dig, sizeof(dig));
}

inline void kdfSha256(const uint8_t *key, size_t keyLen, const char *label, const uint8_t *ctx, size_t ctxLen,
                      uint8_t *out, size_t outLen) {
    size_t labelLen = 0;
    while (label[labelLen]) ++labelLen;
    uint16_t bits = uint16_t(outLen * 8);
    uint8_t buf[256], dig[32];
    size_t done = 0;
    for (uint16_t i = 1; done < outLen; ++i) {
        size_t n = 0;
        buf[n++] = uint8_t(i & 0xffu); buf[n++] = uint8_t(i >> 8);
        for (size_t k = 0; k < labelLen; ++k) buf[n++] = uint8_t(label[k]);
        for (size_t k = 0; k < ctxLen; ++k) buf[n++] = ctx[k];
        buf[n++] = uint8_t(bits & 0xffu); buf[n++] = uint8_t(bits >> 8);
        hmacSha256(key, keyLen, buf, n, dig);
        size_t take = outLen - done < 32 ? outLen - done : 32;
        for (size_t k = 0; k < take; ++k) out[done + k] = dig[k];
        done += take;
    }
    wipe(buf, sizeof(buf)); wipe(dig, sizeof(dig));
}

/* ---------------- AES-128 (FIPS 197) ---------------- */
inline const uint8_t kAesSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

inline const uint8_t kAesInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d,
};

inline uint8_t xtime(uint8_t x) { return uint8_t((x << 1) ^ ((x & 0x80u) ? 0x1bu : 0u)); }
inline uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1u) r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

inline void aes128Expand(const uint8_t key[16], uint8_t rk[176]) {
    static const uint8_t rcon[10] = { 0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36 };
    for (unsigned i = 0; i < 16; ++i) rk[i] = key[i];
    for (unsigned r = 0; r < 10; ++r) {
        uint8_t *prev = rk + r * 16;
        uint8_t *cur = prev + 16;
        cur[0] = uint8_t(prev[0] ^ kAesSbox[prev[13]] ^ rcon[r]);
        cur[1] = uint8_t(prev[1] ^ kAesSbox[prev[14]]);
        cur[2] = uint8_t(prev[2] ^ kAesSbox[prev[15]]);
        cur[3] = uint8_t(prev[3] ^ kAesSbox[prev[12]]);
        for (unsigned i = 4; i < 16; ++i) cur[i] = uint8_t(prev[i] ^ cur[i - 4]);
    }
}

inline void aes128EncryptBlock(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (unsigned i = 0; i < 16; ++i) s[i] = uint8_t(in[i] ^ rk[i]);
    for (unsigned r = 1; r <= 10; ++r) {
        for (unsigned i = 0; i < 16; ++i) s[i] = kAesSbox[s[i]];
        uint8_t t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
        if (r < 10) {
            for (unsigned c = 0; c < 4; ++c) {
                uint8_t *p = s + 4 * c;
                uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                uint8_t xr = uint8_t(a0 ^ a1 ^ a2 ^ a3);
                p[0] = uint8_t(a0 ^ xr ^ xtime(uint8_t(a0 ^ a1)));
                p[1] = uint8_t(a1 ^ xr ^ xtime(uint8_t(a1 ^ a2)));
                p[2] = uint8_t(a2 ^ xr ^ xtime(uint8_t(a2 ^ a3)));
                p[3] = uint8_t(a3 ^ xr ^ xtime(uint8_t(a3 ^ a0)));
            }
        }
        const uint8_t *kr = rk + r * 16;
        for (unsigned i = 0; i < 16; ++i) s[i] ^= kr[i];
    }
    for (unsigned i = 0; i < 16; ++i) out[i] = s[i];
}

inline void aes128DecryptBlock(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (unsigned i = 0; i < 16; ++i) s[i] = uint8_t(in[i] ^ rk[160 + i]);
    for (unsigned r = 9; ; --r) {
        uint8_t t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
        t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
        for (unsigned i = 0; i < 16; ++i) s[i] = kAesInvSbox[s[i]];
        const uint8_t *kr = rk + r * 16;
        for (unsigned i = 0; i < 16; ++i) s[i] ^= kr[i];
        if (r == 0) break;
        for (unsigned c = 0; c < 4; ++c) {
            uint8_t *p = s + 4 * c;
            uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
            p[0] = uint8_t(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
            p[1] = uint8_t(gmul(a0, 9)  ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
            p[2] = uint8_t(gmul(a0, 13) ^ gmul(a1, 9)  ^ gmul(a2, 14) ^ gmul(a3, 11));
            p[3] = uint8_t(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9)  ^ gmul(a3, 14));
        }
    }
    for (unsigned i = 0; i < 16; ++i) out[i] = s[i];
}

/* RFC 3394 AES-128 Key Unwrap: wrappedLen = 8*(n+1), n >= 2. Returns 0 if IV == 0xA6..A6. */
inline int aes128Unwrap(const uint8_t kek[16], const uint8_t *wrapped, size_t wrappedLen,
                        uint8_t *out, size_t *outLen) {
    if (wrappedLen < 24 || (wrappedLen % 8) != 0) return -1;
    size_t n = (wrappedLen / 8) - 1;
    if (n * 8 > *outLen) return -1;
    uint8_t rk[176];
    aes128Expand(kek, rk);
    uint8_t a[8];
    for (unsigned i = 0; i < 8; ++i) a[i] = wrapped[i];
    for (size_t i = 0; i < n * 8; ++i) out[i] = wrapped[8 + i];
    uint8_t blk[16];
    for (int j = 5; j >= 0; --j) {
        for (size_t i = n; i >= 1; --i) {
            uint64_t t = uint64_t(n) * uint64_t(j) + uint64_t(i);
            for (unsigned b = 0; b < 8; ++b) blk[b] = uint8_t(a[b] ^ uint8_t((t >> (56 - 8 * b)) & 0xffu));
            for (unsigned b = 0; b < 8; ++b) blk[8 + b] = out[(i - 1) * 8 + b];
            aes128DecryptBlock(rk, blk, blk);
            for (unsigned b = 0; b < 8; ++b) a[b] = blk[b];
            for (unsigned b = 0; b < 8; ++b) out[(i - 1) * 8 + b] = blk[8 + b];
        }
    }
    wipe(rk, sizeof(rk)); wipe(blk, sizeof(blk));
    uint8_t iv[8] = { 0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6,0xa6 };
    if (!ctMemEq(a, iv, 8)) { wipe(out, n * 8); return -1; }
    *outLen = n * 8;
    return 0;
}

/* RFC 4493 AES-128-CMAC */
inline void aes128Cmac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t mac[16]) {
    uint8_t rk[176], zero[16] = {}, l[16], k1[16], k2[16], x[16] = {}, y[16], last[16] = {};
    aes128Expand(key, rk);
    aes128EncryptBlock(rk, zero, l);
    auto dbl = [](const uint8_t in[16], uint8_t out[16]) {
        uint8_t carry = 0;
        for (int i = 15; i >= 0; --i) {
            uint8_t next = uint8_t(in[i] >> 7);
            out[i] = uint8_t((in[i] << 1) | carry);
            carry = next;
        }
        if (carry) out[15] ^= 0x87u;
    };
    dbl(l, k1); dbl(k1, k2);
    size_t nblocks = (len + 15) / 16;
    bool complete = len > 0 && (len % 16) == 0;
    if (!nblocks) nblocks = 1;
    for (size_t i = 0; i + 1 < nblocks; ++i) {
        for (unsigned j = 0; j < 16; ++j) y[j] = uint8_t(x[j] ^ msg[i * 16 + j]);
        aes128EncryptBlock(rk, y, x);
    }
    size_t off = (nblocks - 1) * 16;
    if (complete) {
        for (unsigned j = 0; j < 16; ++j) last[j] = uint8_t(msg[off + j] ^ k1[j]);
    } else {
        size_t rem = len - off;
        for (size_t j = 0; j < rem; ++j) last[j] = msg[off + j];
        last[rem] = 0x80u;
        for (unsigned j = 0; j < 16; ++j) last[j] ^= k2[j];
    }
    for (unsigned j = 0; j < 16; ++j) y[j] = uint8_t(x[j] ^ last[j]);
    aes128EncryptBlock(rk, y, mac);
    wipe(rk, sizeof(rk)); wipe(l, sizeof(l)); wipe(k1, sizeof(k1)); wipe(k2, sizeof(k2));
    wipe(x, sizeof(x)); wipe(y, sizeof(y)); wipe(last, sizeof(last));
}

}  // namespace wpa2detail

/* ---------------- WPA2-PSK 4-Way Handshake Engine ---------------- */
struct Wpa2KeyResult {
    bool installPtk = false;
    bool installGtk = false;
    bool installIgtk = false;
    uint8_t tk[16] = {};
    uint8_t pairwiseCipher = 4;  /* 4 = CCMP */
    uint8_t gtk[32] = {};
    uint8_t gtkLen = 0;
    uint8_t gtkIndex = 0;
    uint8_t groupCipher = 4;
    uint64_t gtkRsc = 0;
    uint8_t igtk[16] = {};
    uint8_t igtkIndex = 0;
    uint64_t igtkIpn = 0;
};

struct Wpa2Handshake {
    bool active = false;
    bool havePmk = false;
    uint8_t pmk[32] = {};
    int state = 0; /* 0 wait M1, 1 M2 sent, 2 done */
    uint8_t aa[6] = {}, spa[6] = {};
    uint8_t anonce[32] = {}, snonce[32] = {}, replay[8] = {};
    bool replaySeen = false;
    uint8_t ptk[48] = {}, nextPtk[48] = {};
    bool haveNextPtk = false;
    uint8_t apRsn[64] = {}, ownRsn[64] = {};
    uint8_t apRsnLen = 0, ownRsnLen = 0;
    uint8_t pairwise = 4, group = 4, akm = 2;
    uint8_t eapolVer = 2;
    int badMic = 0;
};

enum Wpa2Action : int {
    kWpa2Ignore = 0,
    kWpa2SendOnly = 1,       /* send outEapol (M2) */
    kWpa2InstallAndAuth = 2, /* send outEapol (M4), install PTK+GTK, then AUTHORIZE */
    kWpa2GroupRekey = 3,     /* send outEapol (Group M2), install GTK */
    kWpa2Error = -1,
};

inline bool wpa2DerivePmk(const char *pass, size_t passLen, const uint8_t *ssid, size_t ssidLen, uint8_t pmk[32]) {
    if (!pass || !ssid || !ssidLen || ssidLen > 32) return false;
    if (passLen == 64) {
        auto hexVal = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (unsigned i = 0; i < 32; ++i) {
            int hi = hexVal(pass[2 * i]), lo = hexVal(pass[2 * i + 1]);
            if (hi < 0 || lo < 0) return false;
            pmk[i] = uint8_t((hi << 4) | lo);
        }
        return true;
    }
    if (passLen < 8 || passLen > 63) return false;
    wpa2detail::pbkdf2Sha1(reinterpret_cast<const uint8_t *>(pass), passLen, ssid, ssidLen, 4096, pmk, 32);
    return true;
}

inline void wpa2Start(Wpa2Handshake &h, const uint8_t pmk[32], const uint8_t aa[6], const uint8_t spa[6],
                      const uint8_t *apRsn, uint8_t apRsnLen, const uint8_t *ownRsn, uint8_t ownRsnLen,
                      uint8_t akm, uint8_t pairwise, uint8_t group) {
    wpa2detail::wipe(&h, sizeof(h));
    h.active = true;
    h.havePmk = true;
    for (unsigned i = 0; i < 32; ++i) h.pmk[i] = pmk[i];
    for (unsigned i = 0; i < 6; ++i) { h.aa[i] = aa[i]; h.spa[i] = spa[i]; }
    h.apRsnLen = apRsnLen <= 64 ? apRsnLen : 64;
    for (unsigned i = 0; i < h.apRsnLen; ++i) h.apRsn[i] = apRsn[i];
    h.ownRsnLen = ownRsnLen <= 64 ? ownRsnLen : 64;
    for (unsigned i = 0; i < h.ownRsnLen; ++i) h.ownRsn[i] = ownRsn[i];
    h.akm = akm ? akm : 2;
    h.pairwise = pairwise ? pairwise : 4;
    h.group = group ? group : 4;
    h.eapolVer = 2;
}

inline int wpa2OnEapol(Wpa2Handshake &h, const uint8_t *f, uint32_t len, const uint8_t randSnonce[32],
                       uint8_t *outEapol, uint32_t outCap, uint32_t *outLen, Wpa2KeyResult &keys) {
    using namespace wpa2detail;
    *outLen = 0;
    keys = Wpa2KeyResult{};
    if (!h.active || !h.havePmk) return kWpa2Ignore;
    enum { K_DESC = 4, K_INFO = 5, K_REPLAY = 9, K_NONCE = 17, K_RSC = 65, K_MIC = 81, K_DATALEN = 97, K_DATA = 99 };
    enum { KI_VER = 0x0007, KI_PAIRWISE = 0x0008, KI_INSTALL = 0x0040, KI_ACK = 0x0080, KI_MIC = 0x0100,
           KI_SECURE = 0x0200, KI_ENCRYPTED = 0x1000 };

    if (len < K_DATA || f[1] != 3 || f[K_DESC] != 2) return kWpa2Ignore;
    uint16_t info = be16(f + K_INFO), dataLen = be16(f + K_DATALEN);
    bool useSha256 = (h.akm == 6 || h.akm == 8);
    uint16_t wantVer = useSha256 ? 3u : 2u; /* AKM 2 = ver 2 (HMAC-SHA1/AES), AKM 6/8 = ver 3 or 0 (CMAC) */
    uint16_t gotVer = info & KI_VER;
    if ((uint32_t)K_DATA + dataLen > len) return kWpa2Ignore;
    if (gotVer != wantVer && !(useSha256 && gotVer == 0)) return kWpa2Ignore;

    auto cmpBytes = [](const uint8_t *a, const uint8_t *b, size_t n) -> int {
        for (size_t i = 0; i < n; ++i) if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        return 0;
    };
    if (h.replaySeen && cmpBytes(f + K_REPLAY, h.replay, 8) <= 0 && (info & KI_MIC)) return kWpa2Ignore;

    auto calcMic = [&](const uint8_t kck[16], const uint8_t *frame, size_t flen, uint8_t mic[16]) {
        uint8_t copy[512];
        if (flen > sizeof(copy)) return;
        for (size_t i = 0; i < flen; ++i) copy[i] = frame[i];
        for (unsigned i = 0; i < 16; ++i) copy[K_MIC + i] = 0;
        if (useSha256) {
            aes128Cmac(kck, copy, flen, mic);
        } else {
            uint8_t d[20];
            hmacSha1(kck, 16, copy, flen, d);
            for (unsigned i = 0; i < 16; ++i) mic[i] = d[i];
            wipe(d, sizeof(d));
        }
        wipe(copy, flen);
    };

    auto buildKey = [&](uint16_t kinfo, const uint8_t replay[8], const uint8_t *nonce,
                        const uint8_t *data, uint16_t dlen, const uint8_t kck[16]) -> uint32_t {
        uint32_t total = K_DATA + dlen;
        if (total > outCap) return 0;
        for (uint32_t i = 0; i < total; ++i) outEapol[i] = 0;
        outEapol[0] = h.eapolVer;
        outEapol[1] = 3;
        putBe16(outEapol + 2, uint16_t(total - 4));
        outEapol[K_DESC] = 2;
        putBe16(outEapol + K_INFO, kinfo);
        for (unsigned i = 0; i < 8; ++i) outEapol[K_REPLAY + i] = replay[i];
        if (nonce) for (unsigned i = 0; i < 32; ++i) outEapol[K_NONCE + i] = nonce[i];
        putBe16(outEapol + K_DATALEN, dlen);
        for (uint16_t i = 0; i < dlen; ++i) outEapol[K_DATA + i] = data[i];
        if (kinfo & KI_MIC) calcMic(kck, outEapol, total, outEapol + K_MIC);
        return total;
    };

    /* Message 1 */
    if ((info & KI_PAIRWISE) && (info & KI_ACK) && !(info & KI_MIC)) {
        h.eapolVer = (f[0] == 1 || f[0] == 2) ? f[0] : 2;
        for (unsigned i = 0; i < 32; ++i) { h.anonce[i] = f[K_NONCE + i]; h.snonce[i] = randSnonce[i]; }
        uint8_t pdata[76];
        bool aaFirst = cmpBytes(h.aa, h.spa, 6) < 0;
        for (unsigned i = 0; i < 6; ++i) {
            pdata[i] = aaFirst ? h.aa[i] : h.spa[i];
            pdata[6 + i] = aaFirst ? h.spa[i] : h.aa[i];
        }
        bool anFirst = cmpBytes(h.anonce, h.snonce, 32) < 0;
        for (unsigned i = 0; i < 32; ++i) {
            pdata[12 + i] = anFirst ? h.anonce[i] : h.snonce[i];
            pdata[44 + i] = anFirst ? h.snonce[i] : h.anonce[i];
        }
        if (useSha256) kdfSha256(h.pmk, 32, "Pairwise key expansion", pdata, 76, h.nextPtk, 48);
        else           prfSha1(h.pmk, 32, "Pairwise key expansion", pdata, 76, h.nextPtk, 48);
        wipe(pdata, sizeof(pdata));
        h.haveNextPtk = true;
        *outLen = buildKey(uint16_t(gotVer | KI_PAIRWISE | KI_MIC), f + K_REPLAY, h.snonce,
                           h.ownRsn, h.ownRsnLen, h.nextPtk);
        if (h.state == 0) h.state = 1;
        return *outLen ? kWpa2SendOnly : kWpa2Error;
    }

    auto parseKde = [&](const uint8_t *kd, size_t kdLen) -> bool {
        for (size_t i = 0; i + 2 <= kdLen;) {
            uint8_t id = kd[i], elen = kd[i + 1];
            if (id == 0xdd && elen == 0) break;
            if (i + 2 + elen > kdLen) return false;
            if (id == 0xdd && elen >= 6 && kd[i + 2] == 0x00 && kd[i + 3] == 0x0f && kd[i + 4] == 0xac) {
                if (kd[i + 5] == 1) {
                    size_t gl = size_t(elen) - 6;
                    if (gl >= 16 && gl <= 32) {
                        keys.gtkIndex = kd[i + 6] & 3u;
                        keys.gtkLen = uint8_t(gl);
                        for (size_t k = 0; k < gl; ++k) keys.gtk[k] = kd[i + 8 + k];
                        keys.installGtk = true;
                    }
                } else if (kd[i + 5] == 9 && elen == 28) {
                    uint16_t kid = uint16_t(kd[i + 6] | (uint16_t(kd[i + 7]) << 8));
                    if (kid == 4 || kid == 5) {
                        keys.igtkIndex = uint8_t(kid);
                        keys.igtkIpn = le48(kd + i + 8);
                        for (unsigned k = 0; k < 16; ++k) keys.igtk[k] = kd[i + 14 + k];
                        keys.installIgtk = true;
                    }
                }
            }
            i += 2 + elen;
        }
        return keys.installGtk || keys.installIgtk;
    };

    /* Message 3 */
    if ((info & KI_PAIRWISE) && (info & KI_ACK) && (info & KI_MIC) && (info & KI_INSTALL)) {
        if (!h.haveNextPtk && h.state != 1) return kWpa2Ignore;
        const uint8_t *cand = h.haveNextPtk ? h.nextPtk : h.ptk;
        uint8_t mic[16];
        calcMic(cand, f, len, mic);
        if (!ctMemEq(mic, f + K_MIC, 16)) {
            return (++h.badMic >= 3) ? kWpa2Error : kWpa2Ignore;
        }
        for (unsigned i = 0; i < 8; ++i) h.replay[i] = f[K_REPLAY + i];
        h.replaySeen = true;
        uint8_t plain[256];
        size_t plainLen = sizeof(plain);
        if (!(info & KI_ENCRYPTED) || aes128Unwrap(cand + 16, f + K_DATA, dataLen, plain, &plainLen) != 0) {
            return kWpa2Error;
        }
        bool ok = parseKde(plain, plainLen);
        wipe(plain, sizeof(plain));
        if (!ok || !keys.installGtk) return kWpa2Error;

        *outLen = buildKey(uint16_t(gotVer | KI_PAIRWISE | KI_MIC | KI_SECURE), h.replay, nullptr, nullptr, 0, cand);
        keys.installPtk = true;
        for (unsigned i = 0; i < 16; ++i) keys.tk[i] = cand[32 + i];
        keys.pairwiseCipher = h.pairwise;
        keys.groupCipher = h.group;
        keys.gtkRsc = le64(f + K_RSC);

        if (h.haveNextPtk) {
            for (unsigned i = 0; i < 48; ++i) h.ptk[i] = h.nextPtk[i];
            wipe(h.nextPtk, sizeof(h.nextPtk));
            h.haveNextPtk = false;
        }
        h.state = 2;
        return *outLen ? kWpa2InstallAndAuth : kWpa2Error;
    }

    /* Group Rekey Message 1 */
    if (!(info & KI_PAIRWISE) && (info & KI_ACK) && (info & KI_MIC)) {
        if (h.state < 2) return kWpa2Ignore;
        uint8_t mic[16];
        calcMic(h.ptk, f, len, mic);
        if (!ctMemEq(mic, f + K_MIC, 16)) return kWpa2Ignore;
        for (unsigned i = 0; i < 8; ++i) h.replay[i] = f[K_REPLAY + i];
        h.replaySeen = true;
        uint8_t plain[256];
        size_t plainLen = sizeof(plain);
        if (aes128Unwrap(h.ptk + 16, f + K_DATA, dataLen, plain, &plainLen) != 0) return kWpa2Ignore;
        bool ok = parseKde(plain, plainLen);
        wipe(plain, sizeof(plain));
        if (!ok) return kWpa2Ignore;
        keys.groupCipher = h.group;
        keys.gtkRsc = le64(f + K_RSC);
        *outLen = buildKey(uint16_t(gotVer | KI_MIC | KI_SECURE), h.replay, nullptr, nullptr, 0, h.ptk);
        return *outLen ? kWpa2GroupRekey : kWpa2Ignore;
    }
    return kWpa2Ignore;
}

}  // namespace sm8750wifi
