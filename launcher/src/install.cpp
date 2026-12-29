// After ps5_update.py of the OpenRAC PS5 port. SPDX-License-Identifier: GPL-3.0-or-later
#include "install.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <map>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../third_party/stb/stb_image.h"  // for its inflate
#pragma GCC diagnostic pop

#include "jobs.h"

namespace install {
namespace {
struct Failed { std::string why; };
[[noreturn]] void fail(const std::string& why) { throw Failed{why}; }

std::uint32_t crc32(std::uint32_t crc, const unsigned char* p, std::size_t n) {  // eight bytes at a time
    static const auto table = [] {
        std::array<std::array<std::uint32_t, 256>, 8> t{};
        for (std::uint32_t i = 0; i < 256; i++) { std::uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1; t[0][i] = c; }
        for (std::uint32_t i = 0; i < 256; i++) for (std::size_t k = 1; k < 8; k++) t[k][i] = t[k - 1][i] >> 8 ^ t[0][t[k - 1][i] & 255];
        return t;
    }();
    crc = ~crc;
    for (; n >= 8; p += 8, n -= 8) {
        std::uint32_t a, b;
        std::memcpy(&a, p, 4); std::memcpy(&b, p + 4, 4);
        a ^= crc;
        crc = table[7][a & 255] ^ table[6][a >> 8 & 255] ^ table[5][a >> 16 & 255] ^ table[4][a >> 24] ^ table[3][b & 255] ^ table[2][b >> 8 & 255] ^ table[1][b >> 16 & 255] ^ table[0][b >> 24];
    }
    for (; n; p++, n--) crc = table[0][(crc ^ *p) & 255] ^ crc >> 8;
    return ~crc;
}

struct Fd {
    int fd;
    explicit Fd(int f) : fd(f) {}
    ~Fd() { if (fd >= 0) close(fd); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
using Bytes = std::unique_ptr<unsigned char, void (*)(void*)>;
Bytes room(std::size_t n) { Bytes b(static_cast<unsigned char*>(std::malloc(n + 1)), std::free); if (!b) fail("not enough memory"); return b; }
void read_at(int fd, void* to, std::size_t n, std::uint64_t at) {
    for (std::size_t have = 0; have < n;) {
        const ssize_t got = pread(fd, static_cast<char*>(to) + have, std::min<std::size_t>(n - have, 4 << 20), off_t(at + have));
        if (got <= 0) fail("the download could not be read");
        have += std::size_t(got);
    }
}

struct Entry { std::uint32_t crc = 0; std::uint64_t packed = 0, size = 0, at = 0; int method = 0; };
std::uint32_t le(const unsigned char* p, int n) { std::uint32_t v = 0; for (int i = n; i--;) v = v << 8 | p[i]; return v; }

std::map<std::string, Entry> entries(int fd, const std::string& start) {
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 22) fail("the download is not a zip file");
    const std::uint64_t all = std::uint64_t(st.st_size), tail = std::min<std::uint64_t>(all, 66000);
    std::string b(tail, 0);
    read_at(fd, b.data(), tail, all - tail);
    const std::size_t e = b.rfind("PK\x05\x06");
    if (e == std::string::npos || e + 22 > tail) fail("the download is not a zip file");
    const auto* end = reinterpret_cast<const unsigned char*>(b.data() + e);
    const std::uint32_t count = le(end + 10, 2), size = le(end + 12, 4), from = le(end + 16, 4);
    if (std::uint64_t(from) + size > all) fail("the download is damaged");
    std::string dir(size, 0);
    read_at(fd, dir.data(), size, from);
    std::map<std::string, Entry> out;
    const auto* p = reinterpret_cast<const unsigned char*>(dir.data());
    std::size_t at = 0;
    for (std::uint32_t i = 0; i < count; i++) {
        if (at + 46 > size || le(p + at, 4) != 0x02014b50) fail("the download is damaged");
        const std::size_t n = le(p + at + 28, 2), more = le(p + at + 30, 2) + le(p + at + 32, 2);
        if (at + 46 + n > size) fail("the download is damaged");
        const std::string full(dir, at + 46, n);
        Entry x;
        x.method = int(le(p + at + 10, 2)); x.crc = le(p + at + 16, 4); x.packed = le(p + at + 20, 4); x.size = le(p + at + 24, 4); x.at = le(p + at + 42, 4);
        at += 46 + n + more;
        if (!full.empty() && full.back() == '/') continue;
        const std::string name = full.compare(0, start.size(), start) == 0 ? full.substr(start.size()) : "";
        if (name.empty() || name[0] == '/' || name.find('\\') != std::string::npos || ("/" + name + "/").find("/../") != std::string::npos || name.compare(0, std::strlen(kSpare) + 1, std::string(kSpare) + "/") == 0)
            fail(full + " does not belong in the app");
        if ((x.method != 0 && x.method != 8) || x.size > 0x7fffffff || x.packed > 0x7fffffff) fail(name + " is packed in a way this version does not know");
        out[name] = x;
    }
    return out;
}

// One file of the zip, whole and checked.
Bytes unpack(int fd, const std::string& name, const Entry& x) {
    unsigned char h[30];
    read_at(fd, h, 30, x.at);
    if (le(h, 4) != 0x04034b50) fail("the download is damaged");
    const std::uint64_t from = x.at + 30 + le(h + 26, 2) + le(h + 28, 2);
    Bytes packed = room(x.packed);
    read_at(fd, packed.get(), x.packed, from);
    Bytes out(nullptr, std::free);
    if (x.method == 0) { if (x.packed != x.size) fail(name + " is damaged"); out = std::move(packed); }
    else {
        out = room(x.size);
        if (stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.get()), int(x.size), reinterpret_cast<const char*>(packed.get()), int(x.packed)) != int(x.size)) fail(name + " is damaged");
    }
    if (crc32(0, out.get(), x.size) != x.crc) fail(name + " is damaged");
    return out;
}

bool same(const std::string& path, const Entry& x) {
    const Fd f(open(path.c_str(), O_RDONLY));
    struct stat st;
    if (f.fd < 0 || fstat(f.fd, &st) != 0 || !S_ISREG(st.st_mode) || std::uint64_t(st.st_size) != x.size) return false;
    std::vector<unsigned char> b(4 << 20);
    std::uint32_t crc = 0;
    for (ssize_t n; (n = read(f.fd, b.data(), b.size())) != 0;) { if (n < 0) return false; crc = crc32(crc, b.data(), std::size_t(n)); }
    return crc == x.crc;
}

std::string parent(const std::string& path) { return path.substr(0, path.rfind('/')); }

// Where the app really is: a file made there shows in the app's own view of itself.
std::string app_folder(const std::string& app, const std::string& title, const std::string& places) {
    std::string tried;
    const auto say = [&](const std::string& t) { tried += (tried.empty() ? "" : "; ") + t; };
    for (std::size_t from = 0; from < places.size();) {
        const std::size_t to = std::min(places.find('\n', from), places.size());
        const std::string folder = places.substr(from, to - from) + "/" + title;
        from = to + 1;
        if (!files::exists(folder + "/eboot.bin")) continue;
        const std::string name = ".here-" + std::to_string(std::time(nullptr)), mark = folder + "/" + name;
        const int fd = open(mark.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd < 0) { say(folder + ": " + std::strerror(errno)); continue; }
        close(fd);
        const bool here = files::exists(app + "/" + name);
        unlink(mark.c_str());
        if (here) return folder;
        say(folder + " is another copy");
    }
    fail("the app's own folder was not found" + (tried.empty() ? "" : " (" + tried + ")") + ". Install the new version as you did the first one.");
}

void move(const std::string& from, const std::string& to) { files::make_dirs(parent(to)); if (std::rename(from.c_str(), to.c_str()) != 0) fail(std::strerror(errno)); }

void work(const std::string& source, const std::string& app, const std::string& title, const std::string& places, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on) {
    const std::string root = app_folder(app, title, places), spare = root + "/" + kSpare, fresh = spare + "/new/", old = spare + "/old/";
    std::string error;
    if (!files::remove_tree(spare, error)) fail(error);
    const Fd zip(open(source.c_str(), O_RDONLY));
    if (zip.fd < 0) fail("the download is not there");
    const auto wanted = entries(zip.fd, title + "/");
    for (const char* need : {"eboot.bin", "sce_sys/param.json", "launcher/build.json"}) if (!wanted.count(need)) fail(std::string("the download has no ") + need);
    {
        const Entry& x = wanted.at("sce_sys/param.json");
        const Bytes b = unpack(zip.fd, "param.json", x);
        Json j;
        if (!Json::parse(std::string_view(reinterpret_cast<char*>(b.get()), x.size), j, error) || j["titleId"].str() != title) fail("the download is another app");
    }
    // What this version brought and the next one has not: only files of its own list, never the player's.
    Strings gone, changed;
    if (Json j; Json::parse(files::read(root + "/launcher/files.json").value_or("[]"), j, error))
        for (const Json& f : j.items) { const std::string n = f.str(); if (!n.empty() && n[0] != '/' && ("/" + n + "/").find("/../") == std::string::npos && !wanted.count(n) && files::exists(root + "/" + n) && !files::is_dir(root + "/" + n)) gone.push_back(n); }
    std::uint64_t total = 0, done = 0;
    for (const auto& [name, x] : wanted) {
        if (!go_on()) return;
        if (!same(root + "/" + name, x)) { changed.push_back(name); total += x.size; }
    }
    line("launcher-total: " + std::to_string(total));
    line(std::to_string(changed.size()) + " of " + std::to_string(wanted.size()) + " files are new, " + size_text(total) + "; " + std::to_string(gone.size()) + " go");
    double shown = 0;
    for (const std::string& name : changed) {
        const Entry& x = wanted.at(name);
        const Bytes b = unpack(zip.fd, name, x);
        const std::string to = fresh + name;
        files::make_dirs(parent(to));
        const Fd f(open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0777));
        if (f.fd < 0) fail(name + ": " + std::strerror(errno));
        for (std::uint64_t at = 0; at < x.size;) {
            if (!go_on()) return;
            const ssize_t n = write(f.fd, b.get() + at, std::min<std::uint64_t>(x.size - at, 4 << 20));
            if (n <= 0) fail(name + ": " + std::strerror(errno));
            at += std::uint64_t(n);
            done += std::uint64_t(n);
            if (const double now = now_seconds(); now - shown > .25) { shown = now; line("launcher-copied: " + std::to_string(done)); }
        }
        if (!same(to, x)) fail(name + " was not written whole");
        chmod(to.c_str(), 0777);
    }
    // The change-over. The program that runs is moved aside, not written over: it goes on from there until the restart.
    if (!go_on()) return;
    line("launcher-point-of-no-return");
    usleep(600000);
    if (!go_on()) return;  // a Stop pressed just before still ends it here, with nothing changed
    const auto rank = [](const std::string& n) { return n == "eboot.bin" ? 2 : n == "launcher/build.json" ? 1 : 0; };  // the version's own files last
    std::stable_sort(changed.begin(), changed.end(), [&](const std::string& a, const std::string& b) { return rank(a) < rank(b); });
    Strings moved, placed;
    std::string name;
    try {
        for (const std::string& n : changed) {
            name = n;
            if (files::exists(root + "/" + n)) { move(root + "/" + n, old + n); moved.push_back(n); }
            move(fresh + n, root + "/" + n);
            placed.push_back(n);
        }
        for (const std::string& n : gone) { name = n; move(root + "/" + n, old + n); moved.push_back(n); }
    } catch (const Failed& f) {
        line(name + ": " + f.why + "; everything goes back");
        for (std::size_t i = placed.size(); i--;) std::rename((root + "/" + placed[i]).c_str(), (fresh + placed[i]).c_str());
        for (std::size_t i = moved.size(); i--;) std::rename((old + moved[i]).c_str(), (root + "/" + moved[i]).c_str());
        fail("the files could not be changed over (" + f.why + "). This version is as it was.");
    }
    unlink(source.c_str());
    line("the new version is in place");
}
}  // namespace

int run(const std::string& zip, const std::string& app, const std::string& title, const std::string& places, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on) {
    try { work(zip, app, title, places, line, go_on); return 0; }
    catch (const Failed& f) { line("error: " + f.why); }
    catch (const std::exception& e) { line(std::string("error: ") + e.what()); }
    return 1;
}

std::string title_of(const Paths& paths) {
    Json j;
    std::string error;
    return Json::parse(files::read(paths.app + "/sce_sys/param.json").value_or(""), j, error) ? j["titleId"].str("PPSA94792") : "PPSA94792";
}
}  // namespace install
