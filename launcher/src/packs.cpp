// SPDX-License-Identifier: GPL-3.0-or-later
#include "packs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <thread>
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

// Where the time goes, for the log.
struct Times {
    std::atomic<std::uint64_t> read{0}, decode{0}, check{0}, write{0}, finish{0};
    static std::uint64_t now() { return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); }
};
struct Timed {
    std::atomic<std::uint64_t>& to;
    std::uint64_t began = Times::now();
    explicit Timed(std::atomic<std::uint64_t>& t) : to(t) {}
    ~Timed() { to += Times::now() - began; }
    Timed(const Timed&) = delete;
    Timed& operator=(const Timed&) = delete;
};

// Memory that is used again: the console maps and clears large pieces anew each time they are asked for.
class Buffers {
public:
    using Piece = std::unique_ptr<unsigned char[]>;
    Piece get(std::size_t n) {
        const std::size_t size = round(n);
        {
            const std::scoped_lock hold(m_lock);
            if (auto& v = m_free[size]; !v.empty()) { Piece p = std::move(v.back()); v.pop_back(); m_kept -= size; return p; }
        }
        return Piece(new unsigned char[size]);
    }
    void put(std::size_t n, Piece p) {
        const std::size_t size = round(n);
        const std::scoped_lock hold(m_lock);
        if (p && m_kept + size <= (192u << 20)) { m_kept += size; m_free[size].push_back(std::move(p)); }
    }

private:
    static std::size_t round(std::size_t n) { std::size_t s = 64 << 10; while (s < n) s *= 2; return s; }
    std::mutex m_lock;
    std::map<std::size_t, std::vector<Piece>> m_free;
    std::size_t m_kept = 0;
};

// Threads that check the pictures and put them together. The work waiting never holds more than kWaiting bytes.
class Pool {
public:
    Pool(int threads, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on) : m_line(line), m_go_on(go_on) {
        try {
            for (int i = 0; i < threads; i++) m_threads.emplace_back([this] { serve(); });
        } catch (const std::exception&) {
            if (m_threads.empty()) fail("no thread could be started");
        }
    }
    ~Pool() {
        { const std::scoped_lock hold(m_lock); m_over = true; if (m_why.empty()) m_why = "stopped"; }
        m_more.notify_all();
        m_less.notify_all();
        for (std::thread& t : m_threads) t.join();
    }
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;

    // From any thread; waits while too much is waiting. Throws once anything failed.
    void add(std::size_t bytes, std::function<void()> f) {
        std::unique_lock hold(m_lock);
        while (m_why.empty() && m_bytes && m_bytes + bytes > kWaiting) m_less.wait(hold);
        if (!m_why.empty()) fail(m_why);
        m_bytes += bytes;
        m_left++;
        m_jobs.push_back({bytes, std::move(f)});
        hold.unlock();
        m_more.notify_one();
    }
    // The first failure is the one that is told.
    void failed(const std::string& why) {
        { const std::scoped_lock hold(m_lock); if (m_why.empty()) m_why = why; }
        m_less.notify_all();
    }
    void check() { const std::scoped_lock hold(m_lock); if (!m_why.empty()) fail(m_why); }
    void did(std::uint64_t n) { m_done += n; m_pictures++; }
    // On the job's own thread: tells how far it is and hears a stop, until `ready` and nothing is left to do.
    void wait(const std::function<bool()>& ready) {
        std::unique_lock hold(m_lock);
        for (;;) {
            if (!m_why.empty()) fail(m_why);
            if (!m_left && ready()) break;
            m_less.wait_for(hold, std::chrono::milliseconds(100));
            hold.unlock();
            tell();
            hold.lock();
        }
        hold.unlock();
        m_line("launcher-copied: " + std::to_string(m_done));
    }
    void tell() {
        const double now = now_seconds();
        if (now - m_last > .25) { m_last = now; m_line("launcher-copied: " + std::to_string(m_done)); }
        if (now - m_told > 10) {
            char t[120];
            const std::uint64_t done = m_done;
            const int n = m_pictures;
            std::snprintf(t, sizeof t, "%.0f MB, %d pictures so far: %.0f MB/s, %.0f pictures/s", double(done) / 1e6, n, double(done - m_done_told) / 1e6 / (now - m_told), double(n - m_pictures_told) / (now - m_told));
            m_line(t);
            m_told = now; m_done_told = done; m_pictures_told = n;
        }
        if (!m_go_on()) { failed("stopped"); fail("stopped"); }
    }
    void nudge() { m_less.notify_all(); }

private:
    static constexpr std::size_t kWaiting = 256u << 20;
    struct Job { std::size_t bytes; std::function<void()> f; };
    void serve() {
        std::unique_lock hold(m_lock);
        for (;;) {
            m_more.wait(hold, [this] { return m_over || !m_jobs.empty(); });
            if (m_over) return;
            Job j = std::move(m_jobs.front());
            m_jobs.pop_front();
            const bool go = m_why.empty();
            hold.unlock();
            if (go) {
                try { j.f(); }
                catch (const Failed& f) { failed(f.why); }
                catch (const std::bad_alloc&) { failed("not enough memory"); }
            }
            j.f = nullptr;  // its bytes are free now
            hold.lock();
            m_bytes -= j.bytes;
            m_left--;
            m_less.notify_all();
        }
    }
    const std::function<void(const std::string&)>& m_line;
    const std::function<bool()>& m_go_on;
    std::mutex m_lock;
    std::condition_variable m_more, m_less;
    std::deque<Job> m_jobs;
    std::vector<std::thread> m_threads;
    std::size_t m_bytes = 0, m_left = 0;
    std::string m_why;
    bool m_over = false;
    std::atomic<std::uint64_t> m_done{0};
    std::atomic<int> m_pictures{0};
    double m_last = 0, m_told = now_seconds();
    std::uint64_t m_done_told = 0;
    int m_pictures_told = 0;
};
constexpr int kCheckers = 4;
constexpr std::uint64_t kLargest = 512u << 20;  // one picture

bool wanted(const std::string& name) {
    if (name.empty() || name[0] == '/' || name.find('\\') != std::string::npos || name.find(':') != std::string::npos || ("/" + name + "/").find("/../") != std::string::npos || ("/" + name).find("/.") != std::string::npos) return false;
    if (("/" + name).find("/__MACOSX/") != std::string::npos || strcasestr(("/" + name).c_str(), "/dumps/")) return false;
    if (!ends(name, ".png") && !ends(name, ".dds")) return false;
    // a PCSX2 name, <hashes>-<8 hex digits>: what is not one (a readme's picture, a dump's "-mip1") no game looks for
    const std::string file = stem(name.substr(name.rfind('/') + 1));
    const std::size_t at = file.rfind('-');
    return name.size() < 800 && at != std::string::npos && at && file.size() - at == 9 && std::all_of(file.begin() + long(at) + 1, file.end(), [](unsigned char c) { return std::isxdigit(c); });
}
// All pictures of a pack in one file, textures/levels.pack: the console needs 5 ms to make a file, 100 when several are made at once and
// more the more there are, and writes small ones at 17 MB/s; one large file it writes at 70, 8 MB at a time (measured on it).
// The format is ps5/shell/pack.c's: "ORPACK1\n", the files, each at a multiple of 64; for each folder and file: folder? (4 bytes), the
// length of its path (4), place (8), size (8), path, a folder before what is in it; last where that begins (8) and how many (8).
class Store {
public:
    Store(const std::string& path, Buffers& buffers, Times& times) : m_path(path), m_buffers(buffers), m_times(times) {}
    ~Store() { if (m_fd >= 0) ::close(m_fd); }
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    // Every picture, before the first is written: they lie in this order. Where it begins; 0: it is there already.
    std::uint64_t add(const std::string& name, std::uint64_t size) {
        if (!m_names.insert(name).second) return 0;
        const std::uint64_t at = m_at;
        m_list.push_back({name, at, size});
        m_at += up(size);
        return at;
    }
    void begin() {
        std::string index;
        std::uint64_t n = 0;
        const auto entry = [&](std::uint32_t dir, const std::string& name, std::uint64_t at, std::uint64_t size) {
            const std::uint32_t head[2] = {dir, std::uint32_t(name.size())};
            const std::uint64_t place[2] = {at, size};
            index.append(reinterpret_cast<const char*>(head), 8).append(reinterpret_cast<const char*>(place), 16).append(name);
            n++;
        };
        std::set<std::string> dirs;
        for (const File& f : m_list) for (std::size_t s = 0; (s = f.name.find('/', s)) != std::string::npos; s++) dirs.insert(f.name.substr(0, s));
        for (const std::string& d : dirs) entry(1, d, 0, 0);  // sorted: a folder comes before what is in it
        for (const File& f : m_list) entry(0, f.name, f.at, f.size);
        const std::uint64_t end[2] = {m_at, n};
        index.append(reinterpret_cast<const char*>(end), 16);
        m_size = m_at + index.size();
        m_fd = ::open(m_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (m_fd < 0) fail("cannot write " + m_path + ": " + std::strerror(errno));
        (void)!::ftruncate(m_fd, off_t(m_size));
        unsigned char head[64] = "ORPACK1\n";
        fill(0, head, 64);
        fill(m_at, reinterpret_cast<const unsigned char*>(index.data()), index.size());
    }
    // From any thread, in any order; every byte once.
    void picture(std::uint64_t at, const unsigned char* p, std::uint64_t n) {
        static const unsigned char none[64] = {};
        fill(at, p, n);
        fill(at + n, none, up(n) - n);
    }
    void finish() {
        const Timed t(m_times.finish);
        if (!m_parts.empty()) fail("the archive is damaged: download it again");
        (void)!::fsync(m_fd);
        const int r = ::close(m_fd);
        m_fd = -1;
        if (r != 0) fail("writing failed");
    }

private:
    static constexpr std::uint64_t kPart = 8u << 20;
    struct File { std::string name; std::uint64_t at, size; };
    struct Part { Buffers::Piece bytes; std::uint64_t left; };
    static std::uint64_t up(std::uint64_t n) { return (n + 63) & ~std::uint64_t(63); }
    void fill(std::uint64_t at, const unsigned char* p, std::uint64_t n) {
        while (n) {
            const std::uint64_t k = at / kPart, from = at % kPart, some = std::min(n, kPart - from);
            Part* part;
            {
                const std::scoped_lock hold(m_lock);
                Part& x = m_parts[k];
                if (!x.bytes) x = {m_buffers.get(kPart), std::min(kPart, m_size - k * kPart)};
                part = &x;  // a map's things stay where they are
            }
            std::memcpy(part->bytes.get() + from, p, some);
            Part full;
            {
                const std::scoped_lock hold(m_lock);
                if (!(part->left -= some)) { full = std::move(*part); m_parts.erase(k); }
            }
            if (full.bytes) { write(k * kPart, full.bytes.get(), std::min(kPart, m_size - k * kPart)); m_buffers.put(kPart, std::move(full.bytes)); }
            at += some; p += some; n -= some;
        }
    }
    void write(std::uint64_t at, const unsigned char* p, std::uint64_t n) {
        const std::scoped_lock hold(m_one);  // one at a time is as fast as four
        const Timed t(m_times.write);
        while (n) {
            const ssize_t w = ::pwrite(m_fd, p, n, off_t(at));
            if (w <= 0) fail(w == 0 || errno == ENOSPC ? "there is not enough free space" : std::string("writing failed: ") + std::strerror(errno));
            at += std::uint64_t(w); p += w; n -= std::uint64_t(w);
        }
    }
    std::string m_path;
    Buffers& m_buffers;
    Times& m_times;
    std::vector<File> m_list;
    std::set<std::string> m_names;
    std::map<std::uint64_t, Part> m_parts;
    std::mutex m_lock, m_one;
    std::uint64_t m_at = 64, m_size = 0;
    int m_fd = -1;
};
// What an install has at hand.
struct Work { Store& store; Buffers& buffers; Times& times; int count = 0; std::uint64_t total = 0; std::string how; };
void check(const std::string& name, const unsigned char* p, std::size_t n, std::uint32_t crc) { if (CrcCalc(p, n) != crc) fail(name + " is damaged in the archive: download it again"); }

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

void unzip(int fd, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on, Work& w) {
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
    struct Entry { std::string name; std::uint64_t packed, size, at; std::uint32_t crc; int method; std::uint64_t to = 0; };
    std::vector<Entry> list;
    const auto* d = reinterpret_cast<const unsigned char*>(dir.data());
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
        if (!wanted(x.name)) continue;
        if (x.method != 0 && x.method != 8) fail("this zip is packed in a way that is not supported: unpack it and pack it again as a normal zip");
        if (x.size > kLargest || x.packed > kLargest) fail(x.name + " is too large");
        if (!(x.to = w.store.add(x.name, x.size))) continue;
        w.total += x.size;
        list.push_back(std::move(x));
    }
    w.count = int(list.size());
    if (list.empty()) return;
    line("launcher-total: " + std::to_string(w.total));
    w.how = "zip";
    w.store.begin();
    Pool pool(kCheckers, line, go_on);
    for (const Entry& x : list) {
        pool.tell();
        pool.add(x.packed + x.size, [&pool, &x, &w, fd] {
            Buffers::Piece packed = w.buffers.get(x.packed + 1), out;
            {
                const Timed t(w.times.read);
                unsigned char h[30];
                read_at(fd, h, 30, x.at);
                if (le(h, 4) != 0x04034b50) fail("the zip file is damaged");
                read_at(fd, packed.get(), x.packed, x.at + 30 + le(h + 26, 2) + le(h + 28, 2));
            }
            const unsigned char* bytes = packed.get();
            if (x.method == 8) {
                const Timed t(w.times.decode);
                out = w.buffers.get(x.size + 1);
                if (stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(out.get()), int(x.size), reinterpret_cast<const char*>(packed.get()), int(x.packed)) != int(x.size)) fail(x.name + " is damaged in the archive: download it again");
                bytes = out.get();
            } else if (x.packed != x.size) fail("the zip file is damaged");
            { const Timed t(w.times.check); check(x.name, bytes, x.size, x.crc); }
            w.store.picture(x.to, bytes, x.size);
            w.buffers.put(x.packed + 1, std::move(packed));
            if (out) w.buffers.put(x.size + 1, std::move(out));
            pool.did(x.size);
        });
    }
    pool.wait([] { return true; });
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

// A run of packed bytes that needs nothing of what is before it, and where its bytes lie in the block.
struct Run { std::uint64_t from, packed, at, size; };

// LZMA2 is a row of chunks that say how long they are; 7-Zip starts afresh every so many MB when it packs on several threads.
std::vector<Run> runs(int fd, std::uint64_t from, std::uint64_t left, std::uint64_t want) {
    std::vector<Run> out;
    std::vector<unsigned char> b(1 << 16);
    std::uint64_t base = 0, have = 0, at = 0, made = 0;
    while (made < want) {
        if (at >= left) fail("the 7z file is damaged: download it again");
        if (at < base || at + 6 > base + have) { base = at; have = std::min<std::uint64_t>(left - at, 4096); read_at(fd, b.data(), have, from + at); }
        const unsigned char* h = b.data() + (at - base);
        const std::uint64_t there = left - at;
        const int c = h[0];
        if (!c || (c > 2 && c < 0x80) || there < (c < 0x80 ? 3u : 6u)) fail("the 7z file is damaged: download it again");
        const bool fresh = c == 1 || c >= 0xe0;
        const std::uint64_t size = c < 0x80 ? le(h + 2, 1) + (le(h + 1, 1) << 8) + 1 : (std::uint64_t(c & 31) << 16) + (std::uint64_t(h[1]) << 8) + h[2] + 1;
        const std::uint64_t packed = c < 0x80 ? 3 + size : ((std::uint64_t(h[3]) << 8) + h[4] + 1) + (c >= 0xc0 ? 6 : 5);
        if (out.empty() && !fresh) fail("the 7z file is damaged: download it again");
        if (packed > there) fail("the 7z file is damaged: download it again");
        if (fresh) out.push_back({from + at, 0, made, 0});
        out.back().packed += packed;
        out.back().size += size;
        at += packed;
        made += size;
    }
    if (made != want) fail("the 7z file is damaged: download it again");
    return out;
}

// The pictures of one block. Its runs are unpacked side by side, so a picture's bytes can come from two of them, in any order.
class Block {
public:
    struct Item { std::string name; std::uint64_t at, size; bool has_crc; std::uint32_t crc; std::uint64_t to; };
    Block(Pool& pool, Work& work, std::vector<Item> items) : m_pool(pool), m_work(work), m_items(std::move(items)) {}
    // `n` bytes of the block from `at` on
    void give(std::uint64_t at, const Byte* p, std::size_t n) {
        const std::uint64_t end = at + n;
        auto i = std::upper_bound(m_items.begin(), m_items.end(), at, [](std::uint64_t a, const Item& x) { return a < x.at + x.size; });
        for (; i != m_items.end() && i->at < end; ++i) {
            const std::uint64_t a = std::max(at, i->at), b = std::min(end, i->at + i->size);
            if (b <= a) continue;
            const std::size_t k = std::size_t(i - m_items.begin());
            std::shared_ptr<Part> part;
            {
                const std::scoped_lock hold(m_lock);
                auto& slot = m_parts[k];
                if (!slot) { slot = std::make_shared<Part>(); slot->left = i->size; }
                part = slot;
            }
            std::call_once(part->made, [&] { part->bytes = m_work.buffers.get(i->size); });
            std::memcpy(part->bytes.get() + (a - i->at), p + (a - at), std::size_t(b - a));
            if (part->left.fetch_sub(b - a) != b - a) continue;
            { const std::scoped_lock hold(m_lock); m_parts.erase(k); }
            m_pool.add(i->size, [this, part, item = &*i] {
                if (item->has_crc) { const Timed t(m_work.times.check); check(item->name, part->bytes.get(), item->size, item->crc); }
                m_work.store.picture(item->to, part->bytes.get(), item->size);
                m_work.buffers.put(item->size, std::move(part->bytes));
                m_pool.did(item->size);
            });
        }
    }

private:
    struct Part { std::once_flag made; std::unique_ptr<unsigned char[]> bytes; std::atomic<std::uint64_t> left{0}; };
    Pool& m_pool;
    Work& m_work;
    std::vector<Item> m_items;
    std::mutex m_lock;
    std::map<std::size_t, std::shared_ptr<Part>> m_parts;
};

// The archive's bytes, read by a thread of its own a few pieces ahead: from a USB drive the unpacker would wait for each.
class Ahead {
public:
    Ahead(int fd, std::uint64_t from, std::uint64_t left, Times& times) : m_times(times), m_thread([this, fd, from, left] { serve(fd, from, left); }) {}
    ~Ahead() { { const std::scoped_lock hold(m_lock); m_over = true; } m_change.notify_all(); m_thread.join(); }
    Ahead(const Ahead&) = delete;
    Ahead& operator=(const Ahead&) = delete;
    // The next piece, in place of the last; empty at the end.
    void next(std::vector<unsigned char>& piece) {
        const Timed t(m_times.read);
        std::unique_lock hold(m_lock);
        if (piece.capacity()) m_empty.push_back(std::move(piece));
        piece = {};
        m_change.notify_all();
        m_change.wait(hold, [this] { return !m_ready.empty() || m_end; });
        if (m_ready.empty()) { if (!m_why.empty()) fail(m_why); return; }
        piece = std::move(m_ready.front());
        m_ready.pop_front();
        m_change.notify_all();
    }

private:
    void serve(int fd, std::uint64_t from, std::uint64_t left) {
        try {
            while (left) {
                std::vector<unsigned char> b;
                {
                    std::unique_lock hold(m_lock);
                    m_change.wait(hold, [this] { return m_over || m_ready.size() < 4; });
                    if (m_over) return;
                    if (!m_empty.empty()) { b = std::move(m_empty.back()); m_empty.pop_back(); }
                }
                b.resize(std::size_t(std::min<std::uint64_t>(left, 4 << 20)));
                read_at(fd, b.data(), b.size(), from);
                from += b.size(); left -= b.size();
                { const std::scoped_lock hold(m_lock); m_ready.push_back(std::move(b)); }
                m_change.notify_all();
            }
        } catch (const Failed& f) { const std::scoped_lock hold(m_lock); m_why = f.why; }
        catch (const std::bad_alloc&) { const std::scoped_lock hold(m_lock); m_why = "not enough memory"; }
        { const std::scoped_lock hold(m_lock); m_end = true; }
        m_change.notify_all();
    }
    Times& m_times;
    std::mutex m_lock;
    std::condition_variable m_change;
    std::deque<std::vector<unsigned char>> m_ready;
    std::vector<std::vector<unsigned char>> m_empty;
    std::string m_why;
    bool m_over = false, m_end = false;
    std::thread m_thread;
};

enum class How { Copy, Lzma, Lzma2 };
void unpack(int fd, How how, const Byte* props, const Run& run, Pool& pool, Block& block, Times& times) {
    Ahead ahead(fd, run.from, run.packed, times);
    std::vector<unsigned char> packed;
    CLzma2Dec two;
    CLzmaDec& one = two.decoder;
    LzmaDec_CONSTRUCT(&one)
    struct Done { CLzmaDec& d; ~Done() { LzmaDec_Free(&d, &kAlloc); } } done{one};
    const bool lzma2 = how == How::Lzma2;
    if (how != How::Copy) {
        if ((lzma2 ? Lzma2Dec_Allocate(&two, props[0], &kAlloc) : LzmaDec_Allocate(&one, props, 5, &kAlloc)) != SZ_OK) fail("not enough memory for this 7z: pack it as a zip on a computer");
        if (lzma2) Lzma2Dec_Init(&two); else LzmaDec_Init(&one);
    }
    std::uint64_t left = run.packed, want = run.size, at = run.at;
    size_t have = 0, used = 0;
    while (want) {
        pool.check();
        if (used == have && left) {
            ahead.next(packed);
            have = packed.size(); used = 0;
            if (!have || have > left) fail("the 7z file is damaged: download it again");
            left -= have;
        }
        if (how == How::Copy) {
            if (used == have) fail("the 7z file is damaged");
            const size_t n = size_t(std::min<std::uint64_t>(have - used, want));
            block.give(at, packed.data() + used, n);
            used += n; want -= n; at += n;
            continue;
        }
        if (one.dicPos == one.dicBufSize) one.dicPos = 0;
        const SizeT start = one.dicPos, limit = SizeT(std::min<std::uint64_t>(one.dicBufSize - start, std::min<std::uint64_t>(want, 4 << 20)));
        SizeT n = have - used;
        ELzmaStatus status;
        const std::uint64_t began = Times::now();
        const SRes got = lzma2 ? Lzma2Dec_DecodeToDic(&two, start + limit, packed.data() + used, &n, LZMA_FINISH_ANY, &status) : LzmaDec_DecodeToDic(&one, start + limit, packed.data() + used, &n, LZMA_FINISH_ANY, &status);
        times.decode += Times::now() - began;
        used += n;
        const SizeT made = one.dicPos - start;
        if (got != SZ_OK || (!made && !n && (!left || used != have))) fail("the 7z file is damaged: download it again");
        block.give(at, one.dic + start, made);
        want -= made; at += made;
    }
}

void unseven(int fd, const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on, Work& w) {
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

    // every block's pictures, and all folders, before anything is unpacked
    struct Plan { How how; const Byte* props; std::uint64_t dictionary; std::vector<Run> runs; std::unique_ptr<Block> block; };
    std::vector<std::vector<Block::Item>> items(db.db.NumFolders);
    std::vector<std::uint64_t> filled(db.db.NumFolders, 0);
    std::vector<UInt16> name;
    for (UInt32 i = 0; i < db.NumFiles; i++) {
        const UInt32 f = db.FileToFolder[i];
        const std::uint64_t size = SzArEx_GetFileSize(&db, i);
        std::uint64_t at = 0;
        if (f != UInt32(-1)) { at = filled[f]; filled[f] += size; }
        name.assign(SzArEx_GetFileNameUtf16(&db, i, nullptr), 0);
        SzArEx_GetFileNameUtf16(&db, i, name.data());
        std::string n = utf8(name);
        if (SzArEx_IsDir(&db, i) || !wanted(n)) continue;
        if (size > kLargest) fail(n + " is too large");
        if (!size || f == UInt32(-1)) continue;
        const std::uint64_t place = w.store.add(n, size);
        if (!place) continue;
        w.count++;
        w.total += size;
        const bool has = SzBitWithVals_Check(&db.CRCs, i);
        items[f].push_back({std::move(n), at, size, has, has ? db.CRCs.Vals[i] : 0, place});
    }
    if (!w.count) return;
    line("launcher-total: " + std::to_string(w.total));
    w.store.begin();

    // Declared in this order: the pool's threads end before what they use.
    std::vector<Plan> plans;
    Pool pool(kCheckers, line, go_on);
    std::uint64_t dictionary = 1 << 16;
    for (UInt32 f = 0; f < db.db.NumFolders; f++) {
        if (items[f].empty()) continue;
        pool.tell();
        const size_t at = db.db.FoCodersOffsets[f];
        CSzData data{db.db.CodersData + at, db.db.FoCodersOffsets[f + 1] - at};
        CSzFolder folder;
        if (SzGetNextFolderItem(&folder, &data) != SZ_OK || folder.NumCoders != 1 || folder.NumPackStreams != 1) fail("this 7z is packed in a way that is not supported: unpack it on a computer and pack it as a zip");
        const CSzCoderInfo& how = folder.Coders[0];
        const Byte* props = db.db.CodersData + at + how.PropsOffset;
        const bool lzma2 = how.MethodID == 0x21, lzma = how.MethodID == 0x030101, copy = how.MethodID == 0;
        if (!(lzma2 && how.PropsSize == 1 && props[0] <= 40) && !(lzma && how.PropsSize == 5) && !copy) fail("this 7z is packed in a way that is not supported: unpack it on a computer and pack it as a zip");
        const UInt32 stream = db.db.FoStartPackStreamIndex[f];
        const std::uint64_t from = db.dataPos + db.db.PackPositions[stream], left = db.db.PackPositions[stream + 1] - db.db.PackPositions[stream], want = SzAr_GetFolderUnpackSize(&db.db, f);
        if (filled[f] > want) fail("the 7z file is damaged");
        Plan p{copy ? How::Copy : lzma ? How::Lzma : How::Lzma2, props, 0, {}, std::make_unique<Block>(pool, w, std::move(items[f]))};
        if (lzma) p.dictionary = le(props + 1, 4);
        if (lzma2) p.dictionary = props[0] == 40 ? 0xffffffff : std::uint64_t(2 | (props[0] & 1)) << (props[0] / 2 + 11);
        if (want) p.runs = lzma2 ? runs(fd, from, left, want) : std::vector<Run>{{from, left, 0, want}};
        dictionary = std::max(dictionary, p.dictionary);
        plans.push_back(std::move(p));
    }
    struct Task { const Plan* plan; const Run* run; };
    std::vector<Task> tasks;
    for (const Plan& p : plans) for (const Run& r : p.runs) tasks.push_back({&p, &r});
    // each unpacker holds a whole dictionary: 512 MB together at most
    const std::size_t side = std::min<std::uint64_t>({6, tasks.size(), std::max<std::uint64_t>(1, (512u << 20) / dictionary)});
    {
        char t[160];
        std::snprintf(t, sizeof t, "7z, %zu block%s of %s in %zu part%s, dictionary %.0f MB, %zu unpacking", plans.size(), plans.size() == 1 ? "" : "s", plans.empty() ? "?" : plans[0].how == How::Copy ? "stored bytes" : plans[0].how == How::Lzma ? "LZMA" : "LZMA2", tasks.size(), tasks.size() == 1 ? "" : "s", double(dictionary) / 1048576, side);
        w.how = t;
        line(w.how);
    }
    std::atomic<std::size_t> taken{0}, busy{side};
    std::vector<std::thread> threads;
    const auto work = [&] {
        try { for (std::size_t i; (i = taken++) < tasks.size();) unpack(fd, tasks[i].plan->how, tasks[i].plan->props, *tasks[i].run, pool, *tasks[i].plan->block, w.times); }
        catch (const Failed& f) { pool.failed(f.why); }
        catch (const std::bad_alloc&) { pool.failed("not enough memory"); }
        busy--;
        pool.nudge();
    };
    struct Join { std::vector<std::thread>& t; ~Join() { for (std::thread& x : t) x.join(); } } join{threads};
    try {
        while (threads.size() < side) threads.emplace_back(work);
    } catch (const std::exception&) {
        if (threads.empty()) fail("no thread could be started");
        busy -= side - threads.size();
    }
    pool.wait([&] { return !busy; });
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
        const double began = now_seconds();
        Buffers buffers;
        Times times;
        Store store(beside + "/textures/levels.pack", buffers, times);
        Work w{store, buffers, times, 0, 0, ""};
        {
            const Fd f(archive);
            (ends(file, ".7z") ? unseven : unzip)(f.fd, line, go_on, w);
        }
        if (!w.count) fail("there are no texture pictures in " + file);
        store.finish();
        std::string shown;
        for (const char ch : name) if (static_cast<unsigned char>(ch) >= 32 && ch != '"' && ch != '\\') shown += ch == '_' ? ' ' : ch;
        if (!files::write_whole(beside + "/mod.json", "{\"format\": 1, \"id\": \"" + id + "\", \"name\": \"" + shown + "\", \"game\": \"" + game + "\", \"kind\": \"textures\", \"source\": \"pcsx2\", \"mip_names\": \"both\"}\n", error)) fail(error);
        if (!files::remove_tree(place, error)) fail(error);
        if (std::rename(beside.c_str(), place.c_str()) != 0) fail("cannot put the pack in place: " + std::string(std::strerror(errno)));
        if (!set_on(paths, game, id, true, error)) fail(error);
        char t[300];
        const double spent = std::max(.001, now_seconds() - began), mb = double(w.total) / 1e6;
        std::snprintf(t, sizeof t, "%d pictures, %.0f MB in %.1f s (%.0f MB/s), in ", w.count, mb, spent, mb / spent);
        line(t + place);
        std::snprintf(t, sizeof t, "waiting for the archive %.1f s, unpacking %.1f s, checking %.1f s, writing %.1f s, closing %.1f s (all threads together); ",
                      double(times.read) / 1e9, double(times.decode) / 1e9, double(times.check) / 1e9, double(times.write) / 1e9, double(times.finish) / 1e9);
        line(t + w.how);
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
