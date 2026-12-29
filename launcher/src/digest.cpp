// SPDX-License-Identifier: GPL-3.0-or-later
#include "digest.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace {
constexpr std::uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
constexpr std::uint32_t left(std::uint32_t x, int n) { return x << n | x >> (32 - n); }
constexpr std::uint32_t right(std::uint32_t x, int n) { return x >> n | x << (32 - n); }
}  // namespace

Digest::Digest(bool sha256) : m_256(sha256) {
    constexpr std::uint32_t one[8] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    constexpr std::uint32_t two[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(m_h, sha256 ? two : one, sizeof m_h);
}

void Digest::block(const std::uint8_t* p) {
    std::uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = std::uint32_t(p[i * 4]) << 24 | std::uint32_t(p[i * 4 + 1]) << 16 | std::uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
    std::uint32_t a = m_h[0], b = m_h[1], c = m_h[2], d = m_h[3], e = m_h[4];
    if (!m_256) {
        for (int i = 16; i < 80; i++) w[i] = left(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        for (int i = 0; i < 80; i++) {
            const std::uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            const std::uint32_t k = i < 20 ? 0x5a827999 : i < 40 ? 0x6ed9eba1 : i < 60 ? 0x8f1bbcdc : 0xca62c1d6;
            const std::uint32_t t = left(a, 5) + f + e + k + w[i];
            e = d; d = c; c = left(b, 30); b = a; a = t;
        }
        m_h[0] += a; m_h[1] += b; m_h[2] += c; m_h[3] += d; m_h[4] += e;
        return;
    }
    std::uint32_t f = m_h[5], g = m_h[6], h = m_h[7];
    for (int i = 16; i < 64; i++) {
        const std::uint32_t x = right(w[i - 15], 7) ^ right(w[i - 15], 18) ^ w[i - 15] >> 3, y = right(w[i - 2], 17) ^ right(w[i - 2], 19) ^ w[i - 2] >> 10;
        w[i] = w[i - 16] + x + w[i - 7] + y;
    }
    for (int i = 0; i < 64; i++) {
        const std::uint32_t t = h + (right(e, 6) ^ right(e, 11) ^ right(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        const std::uint32_t u = (right(a, 2) ^ right(a, 13) ^ right(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t; d = c; c = b; b = a; a = t + u;
    }
    m_h[0] += a; m_h[1] += b; m_h[2] += c; m_h[3] += d; m_h[4] += e; m_h[5] += f; m_h[6] += g; m_h[7] += h;
}

void Digest::add(const void* data, std::size_t size) {
    auto* p = static_cast<const std::uint8_t*>(data);
    m_bytes += size;
    if (m_in) {
        const std::size_t n = size < 64 - m_in ? size : 64 - m_in;
        std::memcpy(m_part + m_in, p, n);
        m_in += n; p += n; size -= n;
        if (m_in < 64) return;
        block(m_part);
        m_in = 0;
    }
    for (; size >= 64; p += 64, size -= 64) block(p);
    std::memcpy(m_part, p, size);
    m_in = size;
}

std::string Digest::hex() {
    const std::uint64_t bits = m_bytes * 8;
    const std::uint8_t one = 0x80, zero = 0;
    add(&one, 1);
    while (m_in != 56) add(&zero, 1);
    std::uint8_t n[8];
    for (int i = 0; i < 8; i++) n[i] = std::uint8_t(bits >> (56 - 8 * i));
    add(n, 8);
    std::string out;
    for (int i = 0; i < (m_256 ? 8 : 5); i++) { char t[9]; std::snprintf(t, sizeof t, "%08x", m_h[i]); out += t; }
    return out;
}

std::string sha256_file(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    Digest d(true);
    std::vector<char> b(1 << 16);
    std::size_t n;
    while ((n = std::fread(b.data(), 1, b.size(), f)) > 0) d.add(b.data(), n);
    const bool bad = std::ferror(f);
    std::fclose(f);
    return bad ? std::string() : d.hex();
}
