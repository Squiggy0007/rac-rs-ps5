// One file over HTTPS, its server's certificate checked. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <string>

namespace net {
struct Asked {
    std::string roots;                                   // the certificates trusted, a PEM file
    std::uint64_t from = 0;                              // the first byte wanted: goes on with a file that broke off
    std::function<bool()> go_on;                         // asked often; false ends it
    std::function<bool(const char*, std::size_t)> take;  // each part of the file; false: it could not be kept
    std::function<void(std::uint64_t)> size;             // of the whole file, where the server says it
};
// Follows redirects, https only. False with the reason in `error`; `status` is the server's answer (404: no such file).
bool get(const std::string& url, const Asked& asked, int& status, std::string& error);
}  // namespace net
