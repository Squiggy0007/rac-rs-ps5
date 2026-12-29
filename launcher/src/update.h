// Newer versions of this app, from its own releases (docs in README.md, "Updates"). SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <string>

#include "library.h"

namespace update {
struct Release {
    std::string build, racrs, date, url, sha256;  // "22", RAC-RS's version, "2026-12-28"
    std::uint64_t size = 0;
    Strings notes;
};
// This app's own (launcher/build.json).
Release here(const Paths& paths);
std::string channel(const Paths& paths);  // stable, latest
bool set_channel(const Paths& paths, const std::string& to, std::string& error);
// 1.2 before 1.10: -1, 0, 1.
int compare(const std::string& a, const std::string& b);
// The newest of the channel. An error of "" with no build: nothing is published there yet.
Release newest(const Paths& paths, const std::string& channel, const std::function<bool()>& go_on, std::string& error);
// To `path`, going on where an earlier try broke off; checked against its size and SHA-256.
bool download(const Paths& paths, const Release& r, const std::string& path, const std::function<bool()>& go_on, const std::function<void(std::uint64_t)>& at, std::string& error);
}  // namespace update
