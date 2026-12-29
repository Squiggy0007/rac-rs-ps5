// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "library.h"

namespace files {

bool exists(const std::string& path) { struct stat s; return stat(path.c_str(), &s) == 0; }
bool is_dir(const std::string& path) { struct stat s; return stat(path.c_str(), &s) == 0 && S_ISDIR(s.st_mode); }

std::optional<std::string> read(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return std::nullopt;
    std::string out;
    char b[65536];
    std::size_t n;
    while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
    const bool bad = std::ferror(f);
    std::fclose(f);
    if (bad) return std::nullopt;
    return out;
}

bool make_dirs(const std::string& path) {
    for (std::size_t at = 1; at != std::string::npos;) {
        at = path.find('/', at);
        const std::string part = path.substr(0, at);
        if (mkdir(part.c_str(), 0777) != 0 && !is_dir(part)) return false;
        if (at != std::string::npos) at++;
    }
    return true;
}

bool write_whole(const std::string& path, const std::string& text, std::string& error) {
    make_dirs(path.substr(0, path.rfind('/')));
    const std::string beside = path + ".new";
    std::FILE* f = std::fopen(beside.c_str(), "wb");
    bool ok = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f && std::fclose(f) != 0) ok = false;
    if (ok && std::rename(beside.c_str(), path.c_str()) == 0) return true;
    error = path + ": " + std::strerror(errno);
    std::remove(beside.c_str());
    return false;
}

Strings list(const std::string& dir) {
    Strings out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    while (const dirent* e = readdir(d)) {
        const std::string name = e->d_name;
        if (name != "." && name != "..") out.push_back(name);
    }
    closedir(d);
    std::sort(out.begin(), out.end());
    return out;
}

bool remove_tree(const std::string& path, std::string& error, const std::function<bool()>& go_on) {
    struct stat s;
    if (go_on && !go_on()) { error = "stopped"; return false; }
    if (lstat(path.c_str(), &s) != 0) return errno == ENOENT;
    if (S_ISDIR(s.st_mode)) {
        for (const std::string& name : list(path)) if (!remove_tree(path + "/" + name, error, go_on)) return false;
        if (rmdir(path.c_str()) == 0) return true;
    } else if (unlink(path.c_str()) == 0) return true;
    error = "cannot remove " + path + ": " + std::strerror(errno);
    return false;
}

}  // namespace files
