// SHA-1 and SHA-256 (FIPS 180-4). SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

class Digest {
public:
    explicit Digest(bool sha256);
    void add(const void* data, std::size_t size);
    std::string hex();  // ends it

private:
    void block(const std::uint8_t* p);
    bool m_256;
    std::uint32_t m_h[8];
    std::uint8_t m_part[64];
    std::size_t m_in = 0;
    std::uint64_t m_bytes = 0;
};
// A file's digest in lower-case hex; empty when it cannot be read.
std::string sha256_file(const std::string& path);
