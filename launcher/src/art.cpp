// SPDX-License-Identifier: GPL-3.0-or-later
// The links and the finish are OpenRAC's: launcher/scripts/game_art.py (backgrounds) and disc_prints.py (discs).
#include "art.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "host.h"
#include "net.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 8192
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../third_party/stb/stb_image.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace art {
namespace {
constexpr int kDisc = 256;                // the launcher shows a disc at about 100
constexpr std::size_t kMost = 24u << 20;  // no picture's file is near this

struct Rgb { float r, g, b; };
constexpr Rgb hex(unsigned v) { return {float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255}; }

struct Piece {
    const char* name;
    const char* from;   // under steamgriddb's or launchbox's server
    bool disc;
    Rgb glow, deep;     // a background's: its game's accent, and its bar's ink (palettes.json)
    const char* hub;    // a disc whose scan has no clear middle takes this one's
};
const Piece kPieces[] = {
    {"rac1", "hero/3413ce14d52b87557e87e2c1518c2cbe.jpg", false, hex(0xf5c040), hex(0x2a1800), nullptr},
    {"rac2", "hero/95e1533eb1b20a97777749fb94fdb944.jpg", false, hex(0x31b6e8), hex(0x06233a), nullptr},
    {"rac3", "hero/3bd318565e4adbe5f4b6abf2ffebf3a0.png", false, hex(0xffd23f), hex(0x2a2000), nullptr},
    {"rac1-ntsc", "03c0c663-f1f1-4fbb-adb1-91a44d755eff.png", true, {}, {}, nullptr},
    {"rac2-ntsc", "2b79e872-135c-47a4-a5fa-191483b7a1cf.png", true, {}, {}, nullptr},
    {"rac3-ntsc", "0a3fd622-89ee-44cb-97ff-4167dc56ef76.png", true, {}, {}, nullptr},
    {"rac1-pal", "c1b455c3-82e0-4b55-8e3e-56cc508c6f78.png", true, {}, {}, nullptr},
    {"rac2-pal", "5d66507e-ae5e-406e-b980-3d6c21709fb9.png", true, {}, {}, nullptr},
    {"rac3-pal", "46d42ac4-b987-43b1-b185-b3ecfc802989.png", true, {}, {}, nullptr},
};

struct Picture {
    int w = 0, h = 0;
    std::vector<unsigned char> px;  // RGBA
    unsigned char* at(int x, int y) { return &px[(std::size_t(y) * std::size_t(w) + std::size_t(x)) * 4]; }
    const unsigned char* at(int x, int y) const { return const_cast<Picture*>(this)->at(x, y); }
};

std::string url_of(const Piece& p) {
#ifndef OPENRAC_PS5
    if (const char* other = std::getenv("RACRS_ART")) return std::string(other) + p.from;
#endif
    return (p.disc ? "https://images.launchbox-app.com/" : "https://cdn2.steamgriddb.com/") + std::string(p.from);
}

bool there(const Paths& paths, const std::string& name) { return files::exists(paths.app + "/launcher/art/" + name + ".png") || files::exists(folder(paths) + "/" + name + ".png"); }

bool decode(const std::string& file, Picture& out, bool& clear, std::string& error) {
    int w, h, n;
    unsigned char* p = stbi_load_from_memory(reinterpret_cast<const unsigned char*>(file.data()), int(file.size()), &w, &h, &n, 4);
    if (!p) { error = std::string("not a picture: ") + stbi_failure_reason(); return false; }
    out.w = w; out.h = h;
    out.px.assign(p, p + std::size_t(w) * std::size_t(h) * 4);
    clear = n == 2 || n == 4;
    stbi_image_free(p);
    return true;
}

bool save(const Picture& p, const std::string& path, std::string& error) {
    files::make_dirs(path.substr(0, path.rfind('/')));
    SDL_Surface* s = SDL_CreateSurfaceFrom(p.w, p.h, SDL_PIXELFORMAT_RGBA32, const_cast<unsigned char*>(p.px.data()), p.w * 4);
    const std::string beside = path + ".new";
    const bool ok = s && SDL_SavePNG(s, beside.c_str());
    if (!ok) error = SDL_GetError();
    if (s) SDL_DestroySurface(s);
    if (ok && std::rename(beside.c_str(), path.c_str()) == 0) return true;
    if (ok) error = "cannot write " + path;
    std::remove(beside.c_str());
    return false;
}

float luma(const Rgb& c) { return c.r * .2126f + c.g * .7152f + c.b * .0722f; }
float unit(float v) { return std::clamp(v, 0.f, 1.f); }
Rgb over(const Rgb& a, const Rgb& b, float k) { return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k}; }
Rgb screen(const Rgb& a, const Rgb& b, float k) { return {1 - (1 - a.r) * (1 - b.r * k), 1 - (1 - a.g) * (1 - b.g * k), 1 - (1 - a.b) * (1 - b.b * k)}; }

void blur(std::vector<float>& v, int w, int h, float sigma) {  // three boxes, as Pillow's
    std::vector<float> line;
    const float full = std::sqrt(12 * sigma * sigma / 3 + 1), r = (full - 1) / 2;
    const int whole = int(r);
    const float part = r - float(whole), all = 2 * r + 1;
    const auto pass = [&](float* p, int n, int step) {
        line.resize(std::size_t(n));
        for (int i = 0; i < n; i++) line[std::size_t(i)] = p[i * step];
        const auto get = [&](int i) { return line[std::size_t(std::clamp(i, 0, n - 1))]; };
        float sum = 0;
        for (int i = -whole; i <= whole; i++) sum += get(i);
        for (int i = 0; i < n; i++) {
            p[i * step] = (sum + part * (get(i - whole - 1) + get(i + whole + 1))) / all;
            sum += get(i + whole + 1) - get(i - whole);
        }
    };
    for (int k = 0; k < 3; k++) {
        for (int y = 0; y < h; y++) pass(&v[std::size_t(y) * std::size_t(w)], w, 1);
        for (int x = 0; x < w; x++) pass(&v[std::size_t(x)], h, w);
    }
}

// game_art.py's grade: the launcher's look on a picture.
void grade(Picture& p, const Rgb& acc, const Rgb& deep) {
    const Rgb coal = hex(0x191919);
    const std::size_t n = std::size_t(p.w) * std::size_t(p.h);
    std::vector<Rgb> a(n);
    std::vector<float> l(n);
    for (std::size_t i = 0; i < n; i++) { a[i] = {float(p.px[i * 4]) / 255, float(p.px[i * 4 + 1]) / 255, float(p.px[i * 4 + 2]) / 255}; l[i] = luma(a[i]); }
    std::vector<float> sorted = l;
    std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(n / 2), sorted.end());
    const float med = sorted[n / 2];
    const float g = med >= .3f ? 1 : std::max(.85f, std::log(med + (.3f - med) * .5f) / std::log(std::max(med, 1e-3f)));
    const Rgb shade{coal.r * .7f + acc.r * .105f, coal.g * .7f + acc.g * .105f, coal.b * .7f + acc.b * .105f};
    const float w = float(p.w), h = float(p.h);
    std::vector<float> hi(n);
    for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) {
        const std::size_t i = std::size_t(y) * std::size_t(p.w) + std::size_t(x);
        Rgb c = a[i];
        const float up = std::pow(l[i], g) / std::max(l[i], 1e-4f);
        c = {c.r * up, c.g * up, c.b * up};
        const float most = std::max({c.r, c.g, c.b}), sat = (most - std::min({c.r, c.g, c.b})) / std::max(most, 1e-4f);
        float m = luma(c);
        const float v = 1 + .2f * (1 - sat) * (1 - sat);
        c = {unit(m + (c.r - m) * v), unit(m + (c.g - m) * v), unit(m + (c.b - m) * v)};
        m = luma(c);
        const float k = .34f * std::pow(unit(1 - m / .6f), 1.4f);
        c = over(c, {c.r * .55f + shade.r * .45f, c.g * .55f + shade.g * .45f, c.b * .55f + shade.b * .45f}, k);
        const float dx = (float(x) / w - .5f) / .65f, dy = float(y) / h / 1.1f;
        c = screen(c, acc, std::pow(unit(1 - std::sqrt(dx * dx + dy * dy)), 1.5f) * .26f);
        a[i] = c;
        hi[i] = std::floor(unit((luma(c) - .62f) / .38f) * 255) / 255;
    }
    blur(hi, p.w, p.h, w * .012f);
    const Rgb soft{acc.r * .6f + .4f, acc.g * .6f + .4f, acc.b * .6f + .4f};
    for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) {
        const std::size_t i = std::size_t(y) * std::size_t(p.w) + std::size_t(x);
        const float fx = float(x) / w, fy = float(y) / h;
        Rgb c = screen(a[i], soft, hi[i] * .3f);
        c = over(c, coal, .3f * unit((std::hypot((fx - .5f) / .62f, (fy - .45f) / .85f) - .55f) / .6f));
        const float light = std::pow(unit(1 - std::hypot((fx - .85f) / .7f, (fy + .1f) / .9f)), 1.3f);
        c = screen({c.r * .85f, c.g * .85f, c.b * .85f}, acc, light * .75f);
        c = over(c, deep, std::pow(unit((fy - .45f) / .55f), 1.5f) * .7f);
        c = over(c, deep, .35f * unit(1 - luma(c) / .4f));
        unsigned char* o = &p.px[i * 4];
        o[0] = static_cast<unsigned char>(unit(c.r) * 255 + .5f);
        o[1] = static_cast<unsigned char>(unit(c.g) * 255 + .5f);
        o[2] = static_cast<unsigned char>(unit(c.b) * 255 + .5f);
        o[3] = 255;
    }
}

// disc_prints.py's fit_circle over its outline: the circle nearest the disc's edge.
template <class Solid> bool circle(int w, int h, const Solid& solid, double& cx, double& cy, double& r) {
    double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0, szx = 0, szy = 0, szs = 0, n = 0;
    const auto point = [&](double x, double y) { const double z = x * x + y * y; sx += x; sy += y; sxx += x * x; syy += y * y; sxy += x * y; szx += z * x; szy += z * y; szs += z; n++; };
    for (int y = 0; y < h; y += 2) {
        int a = 0, b = w - 1;
        while (a < w && !solid(a, y)) a++;
        if (a == w) continue;
        while (!solid(b, y)) b--;
        for (const int x : {a, b}) if (x > 1 && x < w - 2) point(x, y);
    }
    for (int x = 0; x < w; x += 2) {
        int a = 0, b = h - 1;
        while (a < h && !solid(x, a)) a++;
        if (a == h) continue;
        while (!solid(x, b)) b--;
        for (const int y : {a, b}) if (y > 1 && y < h - 2) point(x, y);
    }
    if (n < 16) return false;
    double m[3][4] = {{sxx, sxy, sx, szx}, {sxy, syy, sy, szy}, {sx, sy, n, szs}};
    for (int c = 0; c < 3; c++) {
        int best = c;
        for (int k = c + 1; k < 3; k++) if (std::fabs(m[k][c]) > std::fabs(m[best][c])) best = k;
        if (std::fabs(m[best][c]) < 1e-9) return false;
        std::swap(m[c], m[best]);
        for (int k = 0; k < 3; k++) if (k != c) { const double f = m[k][c] / m[c][c]; for (int j = 0; j < 4; j++) m[k][j] -= f * m[c][j]; }
    }
    cx = m[0][3] / m[0][0] / 2;
    cy = m[1][3] / m[1][1] / 2;
    const double q = m[2][3] / m[2][2] + cx * cx + cy * cy;
    r = q > 0 ? std::sqrt(q) : 0;
    return r > 32 && r < std::max(w, h);
}

// The scan centred on its disc, square, at kDisc: each pixel the mean of what it covers.
bool cut(const Picture& in, bool clear, Picture& out, std::string& error) {
    double cx, cy, r;
    const bool found = clear ? circle(in.w, in.h, [&](int x, int y) { return in.at(x, y)[3] > 128; }, cx, cy, r)
                             : circle(in.w, in.h, [&](int x, int y) { const unsigned char* p = in.at(x, y); return std::min({p[0], p[1], p[2]}) < 225; }, cx, cy, r);
    if (!found) { error = "no disc in the scan"; return false; }
    out.w = out.h = kDisc;
    out.px.assign(std::size_t(kDisc) * kDisc * 4, 0);
    const double step = 2 * r / kDisc;
    for (int y = 0; y < kDisc; y++) for (int x = 0; x < kDisc; x++) {
        const int x0 = int(std::floor(cx - r + x * step)), y0 = int(std::floor(cy - r + y * step));
        const int x1 = std::max(x0 + 1, int(std::floor(cx - r + (x + 1) * step))), y1 = std::max(y0 + 1, int(std::floor(cy - r + (y + 1) * step)));
        double c[4] = {};
        for (int v = y0; v < y1; v++) for (int u = x0; u < x1; u++) {
            if (u < 0 || v < 0 || u >= in.w || v >= in.h) continue;
            const unsigned char* p = in.at(u, v);
            const double k = clear ? p[3] / 255. : std::clamp(r - 1.5 - std::hypot(u - cx, v - cy), 0., 1.);
            for (int i = 0; i < 3; i++) c[i] += p[i] * k;
            c[3] += k;
        }
        unsigned char* o = out.at(x, y);
        if (c[3] > 0) for (int i = 0; i < 3; i++) o[i] = static_cast<unsigned char>(c[i] / c[3] + .5);
        o[3] = static_cast<unsigned char>(c[3] / ((x1 - x0) * (y1 - y0)) * 255 + .5);
    }
    return true;
}

void with_hub(Picture& p, const Picture& from) {
    const float c = float(p.w - 1) / 2;
    for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) {
        const float k = unit((.2f - std::hypot(float(x) - c, float(y) - c) / c) * c / 2);
        unsigned char* o = p.at(x, y);
        const unsigned char* i = from.at(x, y);
        for (int n = 0; n < 4; n++) o[n] = static_cast<unsigned char>(float(o[n]) * (1 - k) + float(i[n]) * k + .5f);
    }
}

bool make(const Piece& p, const std::string& file, const std::string& in, const std::string& app, std::string& error) {
    Picture a;
    bool clear = false;
    if (!decode(file, a, clear, error)) return false;
    if (!p.disc) grade(a, p.glow, p.deep);
    else {
        Picture b;
        if (!cut(a, clear, b, error)) return false;
        if (p.hub) {
            std::optional<std::string> other = files::read(in + "/" + p.hub + ".png");
            if (!other && !app.empty()) other = files::read(app + "/" + p.hub + ".png");
            Picture hub;
            bool c = false;
            std::string none;
            if (other && decode(*other, hub, c, none) && hub.w == b.w && hub.h == b.h) with_hub(b, hub);
        }
        a = std::move(b);
    }
    return save(a, in + "/" + p.name + ".png", error);
}
}  // namespace

std::string folder(const Paths& paths) { return paths.data + "/launcher/art"; }

bool wanted(const Paths& paths) { return ini::read_value(files::read(paths.data + "/launcher/launcher.ini").value_or(""), "artwork").value_or("") != "off"; }

bool set_wanted(const Paths& paths, bool on, std::string& error) {
    const std::string path = paths.data + "/launcher/launcher.ini";
    return files::write_whole(path, ini::with_value(files::read(path).value_or(""), "artwork", on ? "on" : "off"), error);
}

bool complete(const Paths& paths) { return std::all_of(std::begin(kPieces), std::end(kPieces), [&](const Piece& p) { return there(paths, p.name); }); }

int fetch(const Paths& paths, const std::function<bool()>& go_on, const std::function<void()>& came, std::string& error) {
    int missing = 0, unreached = 0;
    for (const Piece& p : kPieces) {
        if (there(paths, p.name)) continue;
        missing++;
        if (!go_on() || unreached >= 2) continue;   // no connection: the next start tries again
        std::string file, why;
        int status = 0;
        net::Asked a;
        a.roots = paths.app + "/launcher/cacert.pem";
        a.go_on = go_on;
        a.take = [&](const char* b, std::size_t n) { file.append(b, n); return file.size() < kMost; };
        const bool ok = net::get(url_of(p), a, status, why) && make(p, file, folder(paths), paths.app + "/launcher/art", why);
        host_log((std::string("artwork ") + p.name + ": " + (ok ? "fetched, " + std::to_string(file.size()) + " bytes" : why)).c_str());
        if (ok) { missing--; came(); }
        else { error = why; if (!status) unreached++; }
    }
    if (!missing) error.clear();
    return missing;
}

bool finish(const std::string& name, const std::string& file, const std::string& to, std::string& error) {
    for (const Piece& p : kPieces) if (name == p.name) return make(p, file, to, "", error);
    error = "no such picture";
    return false;
}
}  // namespace art
