// SPDX-License-Identifier: GPL-3.0-or-later
#include "library.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "host.h"

bool Library::load(std::string& error) {
    const std::string path = m_paths.app + "/launcher/games.json";
    const auto text = files::read(path);
    Json j;
    if (!text) { error = path + " is missing"; return false; }
    if (!Json::parse(*text, j, error)) { error = path + ": " + error; return false; }
    m_games.clear();
    for (const Json& g : j["games"].items) {
        Game out;
        out.id = g["id"].str();
        out.title = g["title"].str();
        out.program = g["program"].str();
        out.year = int(g["year"].number);
        for (const Json& d : g["discs"].items) out.discs.push_back({d["serial"].str(), d["region"].str(), d["print"].str("ntsc"), std::uint64_t(d["size"].number), d["plays"].is(true)});
        m_games.push_back(std::move(out));
    }
    if (m_games.empty()) error = path + " lists no game";
    return !m_games.empty();
}

std::string Library::value(const std::string& key, const std::string& otherwise) const {
    return ini::read_value(files::read(m_paths.ini()).value_or(""), key).value_or(otherwise);
}
bool Library::set_value(const std::string& key, const std::string& to, std::string& error) const {
    return files::write_whole(m_paths.ini(), ini::with_value(files::read(m_paths.ini()).value_or(""), key, to), error);
}

namespace {
bool sector(int fd, std::uint32_t n, unsigned char* to) { return pread(fd, to, 2048, off_t(n) * 2048) == 2048; }
std::uint32_t le32(const unsigned char* p) { return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24; }

// The PS2 disc's own word for what it starts: BOOT2 = cdrom0:\SCUS_971.99;1 in SYSTEM.CNF.
std::string serial_of(const std::string& path) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return "";
    unsigned char s[2048];
    std::string found;
    if (sector(fd, 16, s) && std::memcmp(s + 1, "CD001", 5) == 0) {
        std::uint32_t at = le32(s + 156 + 2), left = std::min<std::uint32_t>((le32(s + 156 + 10) + 2047) / 2048, 16), file = 0;
        for (; left && !file && sector(fd, at, s); at++, left--)
            for (int i = 0; i + 33 < 2048 && s[i]; i += s[i])
                if (s[i + 32] >= 10 && i + 33 + 10 <= 2048 && std::memcmp(s + i + 33, "SYSTEM.CNF", 10) == 0) { file = le32(s + i + 2); break; }
        if (file && sector(fd, file, s)) {
            const std::string text(reinterpret_cast<char*>(s), strnlen(reinterpret_cast<char*>(s), 512));
            if (const std::size_t b = text.find("BOOT2"); b != std::string::npos)
                if (const std::size_t from = text.find('\\', b), to = text.find(';', b); from != std::string::npos && to != std::string::npos && to > from && to - from < 20) found = text.substr(from + 1, to - from - 1);
        }
    }
    close(fd);
    return found;
}
}  // namespace
bool is_iso(const std::string& n) { return n.size() > 4 && n[0] != '.' && strcasecmp(n.c_str() + n.size() - 4, ".iso") == 0; }

std::vector<Image> Library::images() const {
    std::vector<Image> out;
    const std::string others = host_other_images();
    std::vector<std::pair<std::string, bool>> places{{m_paths.images(), true}, {m_paths.data, true}};
    if (const std::string chosen = value("folder"); !chosen.empty() && chosen != m_paths.images() && chosen != m_paths.data && ("\n" + others + "\n").find("\n" + chosen + "\n") == std::string::npos) places.push_back({chosen, false});
    for (std::size_t from = 0; from < others.size();) { const std::size_t to = std::min(others.find('\n', from), others.size()); places.push_back({others.substr(from, to - from), false}); from = to + 1; }
    for (const auto& [place, own] : places) for (const std::string& name : files::list(place)) {
        struct stat st;
        Image i;
        i.path = place + "/" + name;
        if (!is_iso(name) || stat(i.path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        i.name = name;
        i.own = own;
        i.size = std::uint64_t(st.st_size);
        i.serial = serial_of(i.path);
        for (const Game& g : m_games) for (const Disc& d : g.discs) if (d.serial == i.serial) { i.game = g.id; i.disc = &d; }
        if (i.serial.empty()) i.why = "not a PS2 disc image, or still being copied";
        else if (!i.disc) i.why = "another game (" + i.serial + ")";
        else if (i.disc->size && i.size < i.disc->size) i.why = "still being copied, or damaged";
        else if (i.disc->size && i.size != i.disc->size) i.why = "changed: not the size of the original disc";
        host_log((i.path + ": " + (i.serial.empty() ? "no serial" : i.serial) + ", " + std::to_string(i.size) + " bytes" + (i.why.empty() ? "" : ", " + i.why)).c_str());
        out.push_back(std::move(i));
    }
    return out;
}

std::string size_text(std::uint64_t bytes) {
    static const char* units[] = {"bytes", "KB", "MB", "GB", "TB"};
    double value = double(bytes);
    int unit = 0;
    while (value >= 1000 && unit < 4) { value /= 1000; unit++; }
    value = unit == 0 ? std::round(value) : std::round(value * 10) / 10;
    if (value >= 1000 && unit < 4) { value /= 1000; unit++; }
    char t[40];
    std::snprintf(t, sizeof t, unit && value < 10 ? "%.1f" : "%.0f", value);

    return std::string(t) + " " + units[unit];
}

std::string elapsed_text(double seconds) {
    const int s = std::max(0, int(std::lround(seconds))), m = s / 60;
    char t[40];
    if (s < 60) std::snprintf(t, sizeof t, "%d s", s);
    else if (m < 60) std::snprintf(t, sizeof t, "%d min %02d s", m, s % 60);
    else std::snprintf(t, sizeof t, "%d h %02d min", m / 60, m % 60);
    return t;
}

static std::string trim(const std::string& s) {
    const std::size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

namespace ini {
namespace {
template <class F> void lines(const std::string& text, F f) {
    for (std::size_t from = 0; from < text.size();) {
        std::size_t to = text.find('\n', from);
        if (to == std::string::npos) to = text.size();
        std::string line = text.substr(from, to - from);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        f(line);
        from = to + 1;
    }
}
bool names(const std::string& line, const std::string& key, std::string* value) {
    const std::string t = trim(line);
    const std::size_t eq = t.find('=');
    if (t.empty() || t[0] == '#' || eq == std::string::npos || trim(t.substr(0, eq)) != key) return false;
    if (value) *value = trim(t.substr(eq + 1));
    return true;
}
}  // namespace

std::optional<std::string> read_value(const std::string& text, const std::string& key) {
    std::optional<std::string> found;
    lines(text, [&](const std::string& l) { std::string v; if (names(l, key, &v)) found = v; });
    return found;
}

std::string with_value(const std::string& text, const std::string& key, const std::string& value) {
    const std::string line = key + " = " + value;
    std::string out;
    bool done = false;
    lines(text, [&](const std::string& l) {
        const bool it = names(l, key, nullptr);
        out += (it ? line : l) + "\n";
        done |= it;
    });
    return done ? out : out + line + "\n";
}
}  // namespace ini
