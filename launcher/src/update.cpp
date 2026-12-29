// SPDX-License-Identifier: GPL-3.0-or-later
#include "update.h"

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <thread>

#include "digest.h"
#include "json.h"
#include "net.h"

namespace update {
namespace {
constexpr const char* kReleases = "https://github.com/Squiggy0007/rac-rs-ps5/releases/download/";

Release of(const Json& j) {
    Release r;
    r.build = j["build"].str();
    r.racrs = j["racrs"].str();
    r.date = j["date"].str();
    r.url = j["url"].str();
    r.sha256 = j["sha256"].str();
    r.size = std::uint64_t(j["size"].number);
    for (const Json& n : j["notes"].items) r.notes.push_back(n.str());
    return r;
}
std::string roots(const Paths& paths) { return paths.app + "/launcher/cacert.pem"; }
std::string releases() {
#ifndef OPENRAC_PS5
    if (const char* other = std::getenv("RACRS_RELEASES")) return other;
#endif
    return kReleases;
}
}  // namespace

Release here(const Paths& paths) {
    Json j;
    std::string error;
    const auto text = files::read(paths.app + "/launcher/build.json");
    if (!text || !Json::parse(*text, j, error)) return {};
    return of(j);
}

std::string channel(const Paths& paths) {
    const std::string c = ini::read_value(files::read(paths.ini()).value_or(""), "updates").value_or("");
    return c == "stable" || c == "off" ? c : "latest";  // until there is a stable build
}

bool set_channel(const Paths& paths, const std::string& to, std::string& error) {
    return files::write_whole(paths.ini(), ini::with_value(files::read(paths.ini()).value_or(""), "updates", to), error);
}

int compare(const std::string& a, const std::string& b) {
    const char *x = a.c_str(), *y = b.c_str();
    while (*x || *y) {
        char *p, *q;
        const long m = std::strtol(x, &p, 10), n = std::strtol(y, &q, 10);
        if (m != n) return m < n ? -1 : 1;
        if (p == x && q == y) return std::strcmp(x, y) < 0 ? -1 : std::strcmp(x, y) > 0;
        x = *p == '.' ? p + 1 : p;
        y = *q == '.' ? q + 1 : q;
    }
    return 0;
}

Release newest(const Paths& paths, const std::string& channel, const std::function<bool()>& go_on, std::string& error) {
    std::string text;
    int status = 0;
    net::Asked a;
    a.roots = roots(paths);
    a.go_on = go_on;
    a.take = [&](const char* p, std::size_t n) { text.append(p, n); return text.size() < (1u << 20); };
    if (!net::get(releases() + channel + "/update.json", a, status, error)) {
        if (status == 404) error.clear();
        return {};
    }
    Json j;
    if (!Json::parse(text, j, error)) return {};
    Release r = of(j);
    if (j["format"].number != 1) { error = "the newest version needs a newer launcher: get it from github.com/Squiggy0007/rac-rs-ps5"; return {}; }
    // Only a file of these releases, whole and named by its digest.
    if (r.build.empty() || r.sha256.size() != 64 || !r.size || r.url.compare(0, releases().size(), releases()) != 0) { error = "the list of versions is not whole"; return {}; }
    return r;
}

bool download(const Paths& paths, const Release& r, const std::string& path, const std::function<bool()>& go_on, const std::function<void(std::uint64_t)>& at, std::string& error) {
    // The part's name holds what it is a part of.
    const std::string part = path + "." + r.sha256.substr(0, 12) + ".part";
    files::make_dirs(path.substr(0, path.rfind('/')));
    struct stat s;
    if (stat(path.c_str(), &s) == 0 && std::uint64_t(s.st_size) == r.size && sha256_file(path) == r.sha256) return true;
    for (int tries = 0;; tries++) {
        std::uint64_t have = stat(part.c_str(), &s) == 0 ? std::uint64_t(s.st_size) : 0;
        if (have > r.size) { std::remove(part.c_str()); have = 0; }
        if (have == r.size) break;
        const std::uint64_t began = have;
        std::FILE* f = std::fopen(part.c_str(), have ? "ab" : "wb");
        if (!f) { error = part + ": " + std::strerror(errno); return false; }
        std::setvbuf(f, nullptr, _IOFBF, 4 << 20);
        net::Asked a;
        a.roots = roots(paths);
        a.from = have;
        a.go_on = go_on;
        bool kept = true;
        a.take = [&](const char* p, std::size_t n) {
            kept = have + n <= r.size && std::fwrite(p, 1, n, f) == n;
            have += n;
            if (kept && at) at(have);
            return kept;
        };
        int status = 0;
        const bool ok = net::get(r.url, a, status, error);
        if (std::fclose(f) != 0) { kept = false; error = part + ": " + std::strerror(errno); }
        if (ok && kept) break;
        if (!kept || (go_on && !go_on()) || (status && status != 200 && status != 206 && status < 500)) return false;
        if (have > began) tries = 0;  // it moves on: another try costs nothing
        if (tries >= 4) return false;
        for (int i = 0; i < 20 && (!go_on || go_on()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (sha256_file(part) != r.sha256) { std::remove(part.c_str()); error = "the download is damaged: try again"; return false; }
    if (std::rename(part.c_str(), path.c_str()) != 0) { error = path + ": " + std::strerror(errno); return false; }
    error.clear();
    return true;
}
}  // namespace update
