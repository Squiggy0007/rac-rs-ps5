// SPDX-License-Identifier: GPL-3.0-or-later
#include "packs.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <set>
#include <strings.h>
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
#include "../third_party/lzma/7z.h"
#include "../third_party/lzma/7zAlloc.h"
#include "../third_party/lzma/7zCrc.h"
#include "../third_party/lzma/Lzma2Dec.h"

#include "host.h"
#include "jobs.h"

namespace packs {
namespace {
struct Failed { std::string why; };
[[noreturn]] void fail(const std::string& why) { throw Failed{why}; }

bool ends(const std::string& s, const char* with) { const std::size_t n = std::strlen(with); return s.size() > n && strcasecmp(s.c_str() + s.size() - n, with) == 0; }
std::string plain(const std::string& s) { std::string o; for (const char ch : s) if (std::isalnum(static_cast<unsigned char>(ch))) o += char(std::toupper(static_cast<unsigned char>(ch))); return o; }
std::string stem(const std::string& name) { return name.substr(0, name.rfind('.')); }

// Hands out the files of an archive in order: writes those that are pictures, checks each.
class Sink {
public:
    Sink(std::string to, std::uint64_t all, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on)
        : m_to(std::move(to)), m_line(line), m_go_on(go_on) { m_line("launcher-total: " + std::to_string(all)); }
    ~Sink() { if (m_fd >= 0) ::close(m_fd); }
    static bool wanted(const std::string& name) {
        if (name.empty() || name[0] == '/' || name.find('\\') != std::string::npos || name.find(':') != std::string::npos || ("/" + name + "/").find("/../") != std::string::npos || ("/" + name).find("/.") != std::string::npos) return false;
        if (("/" + name).find("/__MACOSX/") != std::string::npos || strcasestr(("/" + name).c_str(), "/dumps/")) return false;
        return ends(name, ".png") || ends(name, ".dds");
    }
    void begin(const std::string& name) {
        m_crc = CRC_INIT_VAL;
        m_name = name;
        if (!wanted(name)) return;
        const std::string path = m_to + "/" + name, dir = path.substr(0, path.rfind('/'));
        if (m_dirs.insert(dir).second && !files::make_dirs(dir)) fail("cannot write to " + dir);
        m_fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (m_fd < 0) fail("cannot write " + path + ": " + std::strerror(errno));
        m_files++;
    }
    void bytes(const unsigned char* p, std::size_t n) {
        m_crc = CrcUpdate(m_crc, p, n);
        for (std::size_t done = 0; m_fd >= 0 && done < n;) {
            const ssize_t w = ::write(m_fd, p + done, n - done);
            if (w <= 0) fail(errno == ENOSPC ? "there is not enough free space" : std::string("writing failed: ") + std::strerror(errno));
            done += std::size_t(w);
        }
        m_done += n;
        if (const double now = now_seconds(); now - m_last > .25) { m_last = now; m_line("launcher-copied: " + std::to_string(m_done)); }
        if (!m_go_on()) fail("stopped");
    }
    void end(bool has_crc, std::uint32_t crc) {
        if (m_fd >= 0) { const int r = ::close(m_fd); m_fd = -1; if (r != 0) fail("writing failed"); }
        if (has_crc && CRC_GET_DIGEST(m_crc) != crc) fail(m_name + " is damaged in the archive: download it again");
    }
    int files_written() const { return m_files; }

private:
    std::string m_to, m_name;
    const std::function<void(const std::string&)>& m_line;
    const std::function<bool()>& m_go_on;
    std::set<std::string> m_dirs;
    std::uint64_t m_done = 0;
    std::uint32_t m_crc = 0;
    double m_last = 0;
    int m_fd = -1, m_files = 0;
};

struct Fd {
    int fd;
    explicit Fd(const std::string& path) : fd(::open(path.c_str(), O_RDONLY)) { if (fd < 0) fail("cannot open " + path); }
    ~Fd() { ::close(fd); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};
std::uint64_t size_of(int fd) { struct stat s; return fstat(fd, &s) == 0 ? std::uint64_t(s.st_size) : 0; }
void read_at(int fd, void* to, std::size_t n, std::uint64_t at) {
    for (std::size_t have = 0; have < n;) {
        const ssize_t got = pread(fd, static_cast<char*>(to) + have, std::min<std::size_t>(n - have, 4 << 20), off_t(at + have));
        if (got <= 0) fail("the file ends too early: copy it again");
        have += std::size_t(got);
    }
}

// ---- .zip

std::uint64_t le(const unsigned char* p, int n) { std::uint64_t v = 0; for (int i = n; i--;) v = v << 8 | p[i]; return v; }

void unzip(int fd, const std::string& to, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on, int& count) {
    const std::uint64_t all = size_of(fd), tail = std::min<std::uint64_t>(all, 66000);
    std::string b(tail, 0);
    read_at(fd, b.data(), tail, all - tail);
    const std::size_t e = b.rfind("PK\x05\x06");
    if (e == std::string::npos || e + 22 > tail) fail("not a whole zip file: copy it again");
    const auto* p = reinterpret_cast<const unsigned char*>(b.data() + e);
    std::uint64_t n = le(p + 10, 2), size = le(p + 12, 4), from = le(p + 16, 4);
    if (const std::size_t far = b.rfind("PK\x06\x07", e); far != std::string::npos && far + 20 <= tail && (n == 0xffff || from == 0xffffffff || size == 0xffffffff)) {
        unsigned char h[56];
        read_at(fd, h, 56, le(reinterpret_cast<const unsigned char*>(b.data() + far) + 8, 8));
        if (le(h, 4) != 0x06064b50) fail("the zip file is damaged");
        n = le(h + 32, 8); size = le(h + 40, 8); from = le(h + 48, 8);
    }
    if (from > all || size > all - from || size > 512u << 20) fail("the zip file is damaged");
    std::string dir(size, 0);
    read_at(fd, dir.data(), size, from);
    struct Entry { std::string name; std::uint64_t packed, size, at; std::uint32_t crc; int method; };
    std::vector<Entry> list;
    const auto* d = reinterpret_cast<const unsigned char*>(dir.data());
    std::uint64_t total = 0;
    for (std::uint64_t i = 0, at = 0; i < n; i++) {
        if (at + 46 > size || le(d + at, 4) != 0x02014b50) fail("the zip file is damaged");
        const std::size_t name = le(d + at + 28, 2), extra = le(d + at + 30, 2), note = le(d + at + 32, 2);
        if (at + 46 + name + extra + note > size) fail("the zip file is damaged");
        Entry x{std::string(dir, at + 46, name), le(d + at + 20, 4), le(d + at + 24, 4), le(d + at + 42, 4), std::uint32_t(le(d + at + 16, 4)), int(le(d + at + 10, 2))};
        for (std::size_t q = at + 46 + name, stop = q + extra; q + 4 <= stop;) {
            const std::size_t id = le(d + q, 2), len = le(d + q + 2, 2);
            if (q + 4 + len > stop) break;
            if (id == 1) { std::size_t v = q + 4; for (std::uint64_t* f : {&x.size, &x.packed, &x.at}) if (*f == 0xffffffff && v + 8 <= q + 4 + len) { *f = le(d + v, 8); v += 8; } }
            q += 4 + len;
        }
        at += 46 + name + extra + note;
        std::replace(x.name.begin(), x.name.end(), '\\', '/');
        if (!Sink::wanted(x.name)) continue;
        if (x.method != 0 && x.method != 8) fail("this zip is packed in a way that is not supported: unpack it and pack it again as a normal zip");
        if (x.size > 0x7fffffff || x.packed > 0x7fffffff) fail(x.name + " is too large");
        total += x.size;
        list.push_back(std::move(x));
    }
    Sink sink(to, total, line, go_on);
    for (const Entry& x : list) {
        unsigned char h[30];
        read_at(fd, h, 30, x.at);
        if (le(h, 4) != 0x04034b50) fail("the zip file is damaged");
        std::vector<unsigned char> packed(x.packed + 1), out;
        read_at(fd, packed.data(), x.packed, x.at + 30 + le(h + 26, 2) + le(h + 28, 2));
        const unsigned char* bytes = packed.data();
        if (x.method == 8) {
            out.resize(x.size + 1);
            if (stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.data()), int(x.size), reinterpret_cast<const char*>(packed.data()), int(x.packed)) != int(x.size)) fail(x.name + " is damaged in the archive: download it again");
            bytes = out.data();
        } else if (x.packed != x.size) fail("the zip file is damaged");
        sink.begin(x.name);
        sink.bytes(bytes, x.size);
        sink.end(true, x.crc);
    }
    count = sink.files_written();
}

// ---- .7z, read as a stream: a pack is often one block of several GB, more than 7-Zip's own small reader could hold in memory

struct Look { ISeekInStream vt; int fd; std::uint64_t at, size; };
SRes look_read(ISeekInStreamPtr p, void* to, size_t* n) {
    Look& l = *reinterpret_cast<Look*>(const_cast<ISeekInStream*>(p));
    const ssize_t got = pread(l.fd, to, *n, off_t(l.at));
    if (got < 0) { *n = 0; return SZ_ERROR_READ; }
    *n = size_t(got);
    l.at += std::uint64_t(got);
    return SZ_OK;
}
SRes look_seek(ISeekInStreamPtr p, Int64* pos, ESzSeek origin) {
    Look& l = *reinterpret_cast<Look*>(const_cast<ISeekInStream*>(p));
    const Int64 to = (origin == SZ_SEEK_SET ? 0 : origin == SZ_SEEK_CUR ? Int64(l.at) : Int64(l.size)) + *pos;
    if (to < 0) return SZ_ERROR_READ;
    l.at = std::uint64_t(to);
    *pos = to;
    return SZ_OK;
}
const ISzAlloc kAlloc = {[](ISzAllocPtr, size_t n) -> void* { return n ? std::malloc(n) : nullptr; }, [](ISzAllocPtr, void* p) { std::free(p); }};

std::string utf8(const std::vector<UInt16>& w) {
    std::string o;
    for (std::size_t i = 0; i < w.size() && w[i]; i++) {
        std::uint32_t v = w[i];
        if (v >= 0xd800 && v < 0xdc00 && i + 1 < w.size() && w[i + 1] >= 0xdc00 && w[i + 1] < 0xe000) v = 0x10000 + ((v - 0xd800) << 10) + (w[++i] - 0xdc00);
        if (v < 0x80) o += char(v);
        else if (v < 0x800) { o += char(0xc0 | v >> 6); o += char(0x80 | (v & 63)); }
        else if (v < 0x10000) { o += char(0xe0 | v >> 12); o += char(0x80 | (v >> 6 & 63)); o += char(0x80 | (v & 63)); }
        else { o += char(0xf0 | v >> 18); o += char(0x80 | (v >> 12 & 63)); o += char(0x80 | (v >> 6 & 63)); o += char(0x80 | (v & 63)); }
    }
    return o;
}

void unseven(int fd, const std::string& to, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on, int& count) {
    Look in{{look_read, look_seek}, fd, 0, size_of(fd)};
    CLookToRead2 look;
    LookToRead2_CreateVTable(&look, False);
    std::vector<unsigned char> window(1 << 18);
    look.buf = window.data();
    look.bufSize = window.size();
    look.realStream = &in.vt;
    LookToRead2_INIT(&look)
    CSzArEx db;
    SzArEx_Init(&db);
    struct Free { CSzArEx& db; ~Free() { SzArEx_Free(&db, &kAlloc); } } free_db{db};
    const SRes r = SzArEx_Open(&db, &look.vt, &kAlloc, &kAlloc);
    if (r == SZ_ERROR_UNSUPPORTED) fail("this 7z is packed in a way that is not supported: unpack it on a computer and pack it as a zip");
    if (r != SZ_OK) fail("not a whole 7z file: copy it again");

    std::uint64_t total = 0;
    for (UInt32 i = 0; i < db.NumFiles; i++) total += SzArEx_GetFileSize(&db, i);
    Sink sink(to, total, line, go_on);
    std::vector<unsigned char> packed(1 << 20);
    for (UInt32 f = 0; f < db.db.NumFolders; f++) {
        const size_t at = db.db.FoCodersOffsets[f];
        CSzData data{db.db.CodersData + at, db.db.FoCodersOffsets[f + 1] - at};
        CSzFolder folder;
        if (SzGetNextFolderItem(&folder, &data) != SZ_OK || folder.NumCoders != 1 || folder.NumPackStreams != 1) fail("this 7z is packed in a way that is not supported: unpack it on a computer and pack it as a zip");
        const CSzCoderInfo& how = folder.Coders[0];
        const Byte* props = db.db.CodersData + at + how.PropsOffset;
        const bool lzma2 = how.MethodID == 0x21, lzma = how.MethodID == 0x030101, copy = how.MethodID == 0;
        if (!(lzma2 && how.PropsSize == 1) && !(lzma && how.PropsSize == 5) && !copy) fail("this 7z is packed in a way that is not supported: unpack it on a computer and pack it as a zip");
        const UInt32 stream = db.db.FoStartPackStreamIndex[f];
        std::uint64_t from = db.dataPos + db.db.PackPositions[stream], left = db.db.PackPositions[stream + 1] - db.db.PackPositions[stream];

        // the block's files, in the order of its bytes
        UInt32 file = db.FolderToFile[f];
        const UInt32 last = db.FolderToFile[f + 1];
        std::uint64_t open_left = 0;
        bool open = false;
        std::vector<UInt16> name;
        const auto next = [&] {  // the next file with bytes
            while (!open && file < last) {
                if (db.FileToFolder[file] != f) { file++; continue; }
                name.resize(SzArEx_GetFileNameUtf16(&db, file, nullptr));
                SzArEx_GetFileNameUtf16(&db, file, name.data());
                sink.begin(utf8(name));
                open_left = SzArEx_GetFileSize(&db, file);
                open = true;
                if (!open_left) { sink.end(false, 0); open = false; file++; }
            }
        };
        const auto give = [&](const Byte* p, size_t n) {
            while (n) {
                next();
                if (!open) return;  // more bytes than files: nothing to do with them
                const size_t part = size_t(std::min<std::uint64_t>(n, open_left));
                sink.bytes(p, part);
                p += part; n -= part; open_left -= part;
                if (!open_left) { sink.end(SzBitWithVals_Check(&db.CRCs, file), SzBitWithVals_Check(&db.CRCs, file) ? db.CRCs.Vals[file] : 0); open = false; file++; }
            }
        };

        std::uint64_t want = SzAr_GetFolderUnpackSize(&db.db, f);
        CLzma2Dec two;
        CLzmaDec& one = two.decoder;
        LzmaDec_CONSTRUCT(&one)
        struct Done { CLzmaDec& d; ~Done() { LzmaDec_Free(&d, &kAlloc); } } done{one};
        if (!copy) {
            if ((lzma2 ? Lzma2Dec_Allocate(&two, props[0], &kAlloc) : LzmaDec_Allocate(&one, props, 5, &kAlloc)) != SZ_OK) fail("not enough memory for this 7z: pack it as a zip on a computer");
            if (lzma2) Lzma2Dec_Init(&two); else LzmaDec_Init(&one);
        }
        size_t have = 0, used = 0;
        while (want) {
            if (used == have && left) {
                have = size_t(std::min<std::uint64_t>(left, packed.size()));
                read_at(fd, packed.data(), have, from);
                from += have; left -= have; used = 0;
            }
            if (copy) {
                if (used == have) fail("the 7z file is damaged");
                const size_t n = size_t(std::min<std::uint64_t>(have - used, want));
                give(packed.data() + used, n);
                used += n; want -= n;
                continue;
            }
            if (one.dicPos == one.dicBufSize) one.dicPos = 0;
            const SizeT start = one.dicPos, limit = SizeT(std::min<std::uint64_t>(one.dicBufSize - start, std::min<std::uint64_t>(want, 4 << 20)));
            SizeT n = have - used;
            ELzmaStatus status;
            const SRes got = lzma2 ? Lzma2Dec_DecodeToDic(&two, start + limit, packed.data() + used, &n, LZMA_FINISH_ANY, &status) : LzmaDec_DecodeToDic(&one, start + limit, packed.data() + used, &n, LZMA_FINISH_ANY, &status);
            used += n;
            const SizeT made = one.dicPos - start;
            if (got != SZ_OK || (!made && !n && !left)) fail("the 7z file is damaged: download it again");
            give(one.dic + start, made);
            want -= made;
        }
    }
    count = sink.files_written();
}

// ---- mods/active.txt, as the game's own Mods page writes it (engine/texpack/active.rs)

constexpr const char* kHeader = "# Enabled mods, one id per line, highest priority first. Written by the RAC-RS Launcher.";
std::string trimmed(const std::string& s) { const std::size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r"); return a == std::string::npos ? "" : s.substr(a, b - a + 1); }
Strings active_lines(const std::string& dir) {
    Strings out;
    const std::string text = files::read(dir + "/active.txt").value_or("");
    for (std::size_t from = 0; from < text.size();) { const std::size_t to = std::min(text.find('\n', from), text.size()); if (const std::string l = trimmed(text.substr(from, to - from)); !l.empty() && l != kHeader) out.push_back(l); from = to + 1; }
    return out;
}
bool all_off(const std::string& l) { return strcasecmp(l.c_str(), "# Load texture packs: off") == 0; }
}  // namespace

std::string folder(const Paths& paths) { return paths.data + "/packs"; }
std::string mods(const Paths& paths, const std::string& game) { return game == "rac1" ? paths.data + "/mods" : paths.data + "/" + game + "/mods"; }

std::vector<Archive> archives(const Library& library) {
    Strings places{folder(library.paths()), library.paths().data, library.paths().images()};
    if (const std::string chosen = library.value("folder"); !chosen.empty()) places.push_back(chosen);
    for (int i = 0; i < 8; i++) for (const char* sub : {"", "/packs"}) places.push_back("/mnt/usb" + std::to_string(i) + sub);
    std::vector<Archive> out;
    std::set<std::string> seen;
    for (const std::string& place : places) {
        if (!seen.insert(place).second) continue;
        for (const std::string& name : files::list(place)) {
            struct stat s;
            Archive a{place + "/" + name, name, "", 0};
            if (name[0] == '.' || (!ends(name, ".7z") && !ends(name, ".zip")) || stat(a.path.c_str(), &s) != 0 || !S_ISREG(s.st_mode)) continue;
            a.size = std::uint64_t(s.st_size);
            const std::string words = plain(name);
            for (const Game& g : library.games()) for (const Disc& d : g.discs) if (words.find(plain(d.serial)) != std::string::npos) a.game = g.id;
            out.push_back(std::move(a));
        }
    }
    return out;
}

std::vector<Pack> installed(const Paths& paths, const std::string& game) {
    const std::string dir = mods(paths, game);
    const Strings on = active_lines(dir);
    const bool held = std::any_of(on.begin(), on.end(), all_off);
    std::vector<Pack> out;
    for (const std::string& id : files::list(dir)) {
        if (id[0] == '.' || !files::is_dir(dir + "/" + id + "/textures")) continue;
        Pack p{id, id, !held && std::find(on.begin(), on.end(), id) != on.end()};
        Json j;
        std::string error;
        if (const auto text = files::read(dir + "/" + id + "/mod.json"); text && Json::parse(*text, j, error) && !j["name"].str().empty()) p.name = j["name"].str();
        out.push_back(std::move(p));
    }
    return out;
}

bool set_on(const Paths& paths, const std::string& game, const std::string& id, bool on, std::string& error) {
    const std::string dir = mods(paths, game);
    Strings lines = active_lines(dir);
    const bool held = std::any_of(lines.begin(), lines.end(), all_off);
    lines.erase(std::remove_if(lines.begin(), lines.end(), [&](const std::string& l) { return l == id || l == "# " + id || (on && all_off(l)); }), lines.end());
    if (on) lines.push_back(id);
    std::string text = std::string(kHeader) + "\n";
    (void)held;
    for (const std::string& l : lines) text += l + "\n";
    return files::write_whole(dir + "/active.txt", text, error);
}

bool remove(const Paths& paths, const std::string& game, const std::string& id, std::string& error) {
    if (id.empty() || id[0] == '.' || id.find('/') != std::string::npos) { error = "no such pack"; return false; }
    return set_on(paths, game, id, false, error) && files::remove_tree(mods(paths, game) + "/" + id, error);
}

int install(const Paths& paths, const std::string& game, const std::string& archive, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on) {
    const std::string dir = mods(paths, game), file = archive.substr(archive.rfind('/') + 1), name = stem(file);
    std::string id, error;
    for (const char ch : name) id += std::isalnum(static_cast<unsigned char>(ch)) ? char(std::tolower(static_cast<unsigned char>(ch))) : '-';
    id = id.substr(0, 60);
    while (!id.empty() && id.front() == '-') id.erase(0, 1);
    while (!id.empty() && id.back() == '-') id.pop_back();
    if (id.empty()) id = "pack";
    const std::string beside = dir + "/.new", place = dir + "/" + id;
    static std::once_flag once;
    std::call_once(once, [] { CrcGenerateTable(); });
    try {
        if (!files::remove_tree(beside, error)) fail(error);
        if (!files::make_dirs(beside + "/textures")) fail("cannot write to " + dir);
        line("unpacking " + archive);
        int count = 0;
        {
            const Fd f(archive);
            (ends(file, ".7z") ? unseven : unzip)(f.fd, beside + "/textures", line, go_on, count);
        }
        if (!count) fail("there are no texture pictures in " + file);
        std::string shown;
        for (const char ch : name) if (static_cast<unsigned char>(ch) >= 32 && ch != '"' && ch != '\\') shown += ch == '_' ? ' ' : ch;
        if (!files::write_whole(beside + "/mod.json", "{\"format\": 1, \"id\": \"" + id + "\", \"name\": \"" + shown + "\", \"game\": \"" + game + "\", \"kind\": \"textures\", \"source\": \"pcsx2\", \"mip_names\": \"both\"}\n", error)) fail(error);
        if (!files::remove_tree(place, error)) fail(error);
        if (std::rename(beside.c_str(), place.c_str()) != 0) fail("cannot put the pack in place: " + std::string(std::strerror(errno)));
        if (!set_on(paths, game, id, true, error)) fail(error);
        line(std::to_string(count) + " pictures, in " + place);
        return 0;
    } catch (const Failed& f) {
        std::string ignored;
        files::remove_tree(beside, ignored);
        line("error: " + f.why);
    } catch (const std::bad_alloc&) {
        std::string ignored;
        files::remove_tree(beside, ignored);
        line("error: not enough memory");
    }
    return 1;
}
}  // namespace packs
