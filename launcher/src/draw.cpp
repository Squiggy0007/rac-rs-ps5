// SPDX-License-Identifier: GPL-3.0-or-later
#include "draw.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <tuple>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "../third_party/stb/stb_truetype.h"
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

struct Canvas::Face {
    std::string file;
    stbtt_fontinfo info{};
    float cap = 0.7f;  // a capital's height, of the size
};

namespace {
constexpr int kAtlas = 2048;
constexpr float kPi = 3.14159265f;

struct Point { float x, y; };
using Polyline = std::vector<Point>;

// An SVG path as straight pieces: M L H V C A Z and their small letters.
std::vector<Polyline> flatten(const char* d) {
    std::vector<Polyline> out;
    Point at{0, 0}, start{0, 0};
    char op = 0;
    const char* p = d;
    const auto skip = [&] { while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t') p++; };
    const auto number = [&] { skip(); char* e = nullptr; const float v = strtof(p, &e); if (e == p) p += *p ? 1 : 0; else p = e; return v; };
    // An arc's flags may stand against the next number ("a1 1 0 011-1").
    const auto flag = [&] { skip(); const bool on = *p == '1'; if (*p) p++; return on; };
    const auto to = [&](Point q) { out.back().push_back(q); at = q; };
    for (skip(); *p; skip()) {
        if (std::isalpha(static_cast<unsigned char>(*p))) op = *p++;
        const bool rel = std::islower(static_cast<unsigned char>(op));
        const Point o = rel ? at : Point{0, 0};
        switch (std::toupper(static_cast<unsigned char>(op))) {
            case 'M': { const float x = number(), y = number(); at = start = {o.x + x, o.y + y}; out.push_back({at}); op = rel ? 'l' : 'L'; break; }
            case 'L': { const float x = number(), y = number(); to({o.x + x, o.y + y}); break; }
            case 'H': to({o.x + number(), at.y}); break;
            case 'V': to({at.x, o.y + number()}); break;
            case 'C': {
                float v[6];
                for (float& f : v) f = number();
                const Point a = at, b{o.x + v[0], o.y + v[1]}, c{o.x + v[2], o.y + v[3]}, e{o.x + v[4], o.y + v[5]};
                for (int i = 1; i <= 16; i++) {
                    const float t = float(i) / 16, u = 1 - t;
                    to({u * u * u * a.x + 3 * u * u * t * b.x + 3 * u * t * t * c.x + t * t * t * e.x, u * u * u * a.y + 3 * u * u * t * b.y + 3 * u * t * t * c.y + t * t * t * e.y});
                }
                break;
            }
            case 'A': {
                float rx = std::fabs(number()), ry = std::fabs(number());
                const float turn = number() * kPi / 180;
                const bool large = flag(), sweep = flag();
                const float x = number(), y = number();
                const Point a = at, e{o.x + x, o.y + y};
                if (rx == 0 || ry == 0) { to(e); break; }
                // SVG 1.1, F.6.5
                const float c = std::cos(turn), s = std::sin(turn), dx = (a.x - e.x) / 2, dy = (a.y - e.y) / 2;
                const float x1 = c * dx + s * dy, y1 = -s * dx + c * dy;
                const float big = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
                if (big > 1) { rx *= std::sqrt(big); ry *= std::sqrt(big); }
                const float n = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, q = rx * rx * y1 * y1 + ry * ry * x1 * x1;
                const float k = (large == sweep ? -1.f : 1.f) * std::sqrt(std::max(0.f, n / q));
                const float cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx;
                const float cx = c * cx1 - s * cy1 + (a.x + e.x) / 2, cy = s * cx1 + c * cy1 + (a.y + e.y) / 2;
                const float from = std::atan2((y1 - cy1) / ry, (x1 - cx1) / rx);
                float by = std::atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx) - from;
                if (!sweep && by > 0) by -= 2 * kPi;
                if (sweep && by < 0) by += 2 * kPi;
                for (int i = 1; i <= 24; i++) {
                    const float t = from + by * float(i) / 24, px = rx * std::cos(t), py = ry * std::sin(t);
                    to({c * px - s * py + cx, s * px + c * py + cy});
                }
                at = e;
                break;
            }
            case 'Z': to(start); op = 0; break;
            default: return out;
        }
    }
    return out;
}

float distance(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y, n = dx * dx + dy * dy;
    const float t = n > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / n, 0.f, 1.f) : 0;
    return std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy);
}

unsigned next(std::string_view s, std::size_t& at) {
    const auto c = static_cast<unsigned char>(s[at++]);
    const int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    unsigned v = more == 3 ? c & 7 : more == 2 ? c & 15 : more ? c & 31 : c;
    for (int i = 0; i < more && at < s.size(); i++) v = v << 6 | (static_cast<unsigned char>(s[at++]) & 63);
    return v;
}
}  // namespace

bool Canvas::open(SDL_Renderer* renderer, const std::string& fonts, std::string& error) {
    m_renderer = renderer;
    m_art = fonts + "/art/";
    for (const char* name : {"Inter-Regular.ttf", "Inter-Medium.ttf", "Inter-SemiBold.ttf", "Audiowide-Regular.ttf"}) {
        auto* face = new Face;
        m_faces.push_back(face);
        const std::string path = fonts + "/" + name;
        if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
            char b[65536];
            for (std::size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) face->file.append(b, n);
            std::fclose(f);
        }
        if (face->file.empty() || !stbtt_InitFont(&face->info, reinterpret_cast<const unsigned char*>(face->file.data()), 0)) { error = "cannot read " + path; return false; }
        int x0, y0, x1, y1;
        if (stbtt_GetCodepointBox(&face->info, 'H', &x0, &y0, &x1, &y1)) face->cap = float(y1) * stbtt_ScaleForMappingEmToPixels(&face->info, 1);
    }
    m_atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, kAtlas, kAtlas);
    if (!m_atlas) { error = SDL_GetError(); return false; }
    const std::vector<Uint32> clear(kAtlas * kAtlas, 0x00ffffff);
    SDL_UpdateTexture(m_atlas, nullptr, clear.data(), kAtlas * 4);
    SDL_SetTextureBlendMode(m_atlas, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    return true;
}

Canvas::~Canvas() {
    for (auto& [name, t] : m_masks) SDL_DestroyTexture(t);
    if (m_atlas) SDL_DestroyTexture(m_atlas);
    for (Face* f : m_faces) delete f;
}

void Canvas::begin(Colour back) {
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(m_renderer, &w, &h);
    const float scale = std::min(float(w) / kWidth, float(h) / kHeight);
    if (scale != m_scale) {  // another screen size: everything is made again at it
        m_scale = scale > 0 ? scale : 1;
        for (auto& [name, t] : m_masks) SDL_DestroyTexture(t);
        m_masks.clear();
        m_glyphs.clear();
        m_atlas_x = m_atlas_y = m_atlas_row = 0;
    }
    SDL_SetRenderClipRect(m_renderer, nullptr);
    SDL_SetRenderDrawColorFloat(m_renderer, back.r, back.g, back.b, 1);
    SDL_RenderClear(m_renderer);
}

void Canvas::clip(const SDL_FRect* box) {
    if (!box) { SDL_SetRenderClipRect(m_renderer, nullptr); return; }
    const SDL_Rect r{int(std::floor(box->x * m_scale)), int(std::floor(box->y * m_scale)), int(std::ceil(box->w * m_scale)), int(std::ceil(box->h * m_scale))};
    SDL_SetRenderClipRect(m_renderer, &r);
}

void Canvas::quad(SDL_Texture* t, float x, float y, float w, float h, Colour c, const SDL_FRect* from, float turn) {
    SDL_SetTextureColorModFloat(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaModFloat(t, c.a);
    const SDL_FRect to{x, y, w, h};
    if (turn != 0) SDL_RenderTextureRotated(m_renderer, t, from, &to, turn, nullptr, SDL_FLIP_NONE);
    else SDL_RenderTexture(m_renderer, t, from, &to);
}

void Canvas::look_again() { std::erase_if(m_pictures, [](const auto& p) { return !p.second; }); }

bool Canvas::picture(const std::string& name, float x, float y, float w, float h, float alpha, float across, float turn) {
    const auto [it, first] = m_pictures.try_emplace(name, nullptr);
    if (first) {
        SDL_Surface* s = SDL_LoadPNG((m_art + name + ".png").c_str());
        if (!s && !m_art_more.empty()) s = SDL_LoadPNG((m_art_more + name + ".png").c_str());
        if (s) {
            it->second = SDL_CreateTextureFromSurface(m_renderer, s);
            SDL_DestroySurface(s);
            m_sent++;
        }
        if (it->second) {
            SDL_SetTextureBlendMode(it->second, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(it->second, SDL_SCALEMODE_LINEAR);
        }
    }
    SDL_Texture* t = it->second;
    if (!t) return false;
    const float tw = float(t->w), th = float(t->h), k = std::max(w / tw, h / th);
    const SDL_FRect from{(tw - w / k) * across, (th - h / k) / 2, w / k, h / k};
    // One that turns moves by less than a pixel at a time; one that stands is on whole ones.
    const auto at = [&](float v) { return turn != 0 ? v * m_scale : std::round(v * m_scale); };
    quad(t, at(x), at(y), at(w), at(h), Colour::hex(0xffffff, alpha), &from, turn);
    return true;
}

void Canvas::vertices(const std::vector<SDL_Vertex>& v, const std::vector<int>& i) { SDL_RenderGeometry(m_renderer, nullptr, v.data(), int(v.size()), i.data(), int(i.size())); }

void Canvas::rect(float x, float y, float w, float h, Colour c) {
    SDL_SetRenderDrawColorFloat(m_renderer, c.r, c.g, c.b, c.a);
    const float x0 = std::round(x * m_scale), y0 = std::round(y * m_scale);
    const SDL_FRect r{x0, y0, std::max(1.f, std::round((x + w) * m_scale) - x0), std::max(1.f, std::round((y + h) * m_scale) - y0)};
    SDL_RenderFillRect(m_renderer, &r);
}

SDL_Texture* Canvas::mask(int w, int h, const std::vector<unsigned char>& coverage) {
    std::vector<Uint32> px(std::size_t(w) * std::size_t(h));
    for (std::size_t i = 0; i < px.size(); i++) px[i] = Uint32(coverage[i]) << 24 | 0xffffff;
    SDL_Texture* t = SDL_CreateTexture(m_renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, px.data(), w * 4);
    m_sent++;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    return t;
}

namespace {
struct Box { float x0, y0, x1, y1; };
Box whole(float x, float y, float w, float h, float s) { return {std::round(x * s), std::round(y * s), std::round((x + w) * s), std::round((y + h) * s)}; }
}  // namespace

void Canvas::round(float x, float y, float w, float h, float r, Colour c) {
    const Box b = whole(x, y, w, h, m_scale);
    const float bw = b.x1 - b.x0, bh = b.y1 - b.y0;
    const int n = int(std::min({std::round(r * m_scale), std::floor(bw / 2), std::floor(bh / 2)}));
    if (n < 1) { rect(x, y, w, h, c); return; }
    SDL_Texture*& t = m_masks["r" + std::to_string(n)];
    if (!t) {  // the top left quarter of a circle
        std::vector<unsigned char> v(std::size_t(n) * std::size_t(n));
        for (int j = 0; j < n; j++) for (int i = 0; i < n; i++)
            v[std::size_t(j * n + i)] = (unsigned char)(std::clamp(float(n) - std::hypot(float(n) - float(i) - .5f, float(n) - float(j) - .5f) + .5f, 0.f, 1.f) * 255 + .5f);
        t = mask(n, n, v);
    }
    const float f = float(n);
    SDL_SetTextureColorModFloat(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaModFloat(t, c.a);
    const auto corner = [&](float px, float py, int flip) { const SDL_FRect to{px, py, f, f}; SDL_RenderTextureRotated(m_renderer, t, nullptr, &to, 0, nullptr, SDL_FlipMode(flip)); };
    corner(b.x0, b.y0, SDL_FLIP_NONE);
    corner(b.x1 - f, b.y0, SDL_FLIP_HORIZONTAL);
    corner(b.x0, b.y1 - f, SDL_FLIP_VERTICAL);
    corner(b.x1 - f, b.y1 - f, SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL);
    SDL_SetRenderDrawColorFloat(m_renderer, c.r, c.g, c.b, c.a);
    const SDL_FRect rest[3] = {{b.x0 + f, b.y0, bw - 2 * f, f}, {b.x0, b.y0 + f, bw, bh - 2 * f}, {b.x0 + f, b.y1 - f, bw - 2 * f, f}};
    for (const SDL_FRect& p : rest) if (p.w > 0 && p.h > 0) SDL_RenderFillRect(m_renderer, &p);
}

void Canvas::ring(float x, float y, float w, float h, float r, float thick, Colour c) {
    const Box b = whole(x, y, w, h, m_scale);
    const float bw = b.x1 - b.x0, bh = b.y1 - b.y0, line = std::max(1.f, std::round(thick * m_scale));
    const int n = int(std::max(line + 1, std::min({std::round(r * m_scale), std::floor(bw / 2), std::floor(bh / 2)})));
    SDL_Texture*& t = m_masks["o" + std::to_string(n) + "," + std::to_string(int(line))];
    if (!t) {
        std::vector<unsigned char> v(std::size_t(n) * std::size_t(n));
        for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) {
            const float d = std::hypot(float(n) - float(i) - .5f, float(n) - float(j) - .5f);
            v[std::size_t(j * n + i)] = (unsigned char)(std::clamp(float(n) - d + .5f, 0.f, 1.f) * std::clamp(d - (float(n) - line) + .5f, 0.f, 1.f) * 255 + .5f);
        }
        t = mask(n, n, v);
    }
    const float f = float(n);
    SDL_SetTextureColorModFloat(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaModFloat(t, c.a);
    const auto corner = [&](float px, float py, int flip) { const SDL_FRect to{px, py, f, f}; SDL_RenderTextureRotated(m_renderer, t, nullptr, &to, 0, nullptr, SDL_FlipMode(flip)); };
    corner(b.x0, b.y0, SDL_FLIP_NONE);
    corner(b.x1 - f, b.y0, SDL_FLIP_HORIZONTAL);
    corner(b.x0, b.y1 - f, SDL_FLIP_VERTICAL);
    corner(b.x1 - f, b.y1 - f, SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL);
    SDL_SetRenderDrawColorFloat(m_renderer, c.r, c.g, c.b, c.a);
    const SDL_FRect sides[4] = {{b.x0 + f, b.y0, bw - 2 * f, line}, {b.x0 + f, b.y1 - line, bw - 2 * f, line}, {b.x0, b.y0 + f, line, bh - 2 * f}, {b.x1 - line, b.y0 + f, line, bh - 2 * f}};
    for (const SDL_FRect& p : sides) if (p.w > 0 && p.h > 0) SDL_RenderFillRect(m_renderer, &p);
}

void Canvas::gradient(float x, float y, float w, float h, Colour a, Colour b, bool down) {
    const Box k = whole(x, y, w, h, m_scale);
    const SDL_FColor ca{a.r, a.g, a.b, a.a}, cb{b.r, b.g, b.b, b.a};
    vertices({{{k.x0, k.y0}, ca, {}}, {{k.x1, k.y0}, down ? ca : cb, {}}, {{k.x1, k.y1}, cb, {}}, {{k.x0, k.y1}, down ? cb : ca, {}}}, {0, 1, 2, 0, 2, 3});
}

void Canvas::round_gradient(float x, float y, float w, float h, float r, Colour top, Colour bottom) {
    const Box b = whole(x, y, w, h, m_scale);
    const float n = std::min({r * m_scale, (b.x1 - b.x0) / 2, (b.y1 - b.y0) / 2});
    constexpr int kSteps = 12;
    std::vector<SDL_Vertex> v;
    std::vector<int> i;
    const auto put = [&](float px, float py, float a) {
        const float t = std::clamp((py - b.y0) / std::max(1.f, b.y1 - b.y0), 0.f, 1.f);
        const Colour c = top.mix(bottom, t);
        v.push_back({{px, py}, {c.r, c.g, c.b, c.a * a}, {}});
    };
    // Rings of points half a pixel inside and outside the edge: the edge fades between them.
    const float cx[4] = {b.x1 - n, b.x1 - n, b.x0 + n, b.x0 + n}, cy[4] = {b.y0 + n, b.y1 - n, b.y1 - n, b.y0 + n};
    for (int k = 0; k < 4; k++) for (int s = 0; s <= kSteps; s++) {
        const float a = (float(k) - 1 + float(s) / kSteps) * kPi / 2, dx = std::cos(a), dy = std::sin(a);
        put(cx[k] + dx * (n - .5f), cy[k] + dy * (n - .5f), 1);
        put(cx[k] + dx * (n + .5f), cy[k] + dy * (n + .5f), 0);
    }
    const int count = 4 * (kSteps + 1), half = count / 2;
    for (int k = 0; k + 1 < half; k++) {  // bands across, so each is one height's colour at each side
        const int r0 = k * 2, r1 = (k + 1) * 2, l0 = (count - 1 - k) * 2, l1 = (count - 2 - k) * 2;
        i.insert(i.end(), {l0, r0, r1, l0, r1, l1});
    }
    for (int k = 0; k < count; k++) {
        const int a = k * 2, c = (k + 1) % count * 2;
        i.insert(i.end(), {a, a + 1, c + 1, a, c + 1, c});
    }
    vertices(v, i);
}

void Canvas::corners(float x, float y, float w, float h, float r, Colour c) {
    const Box b = whole(x, y, w, h, m_scale);
    const int n = std::max(1, int(std::round(r * m_scale)));
    SDL_Texture*& t = m_masks["c" + std::to_string(n)];
    if (!t) {
        std::vector<unsigned char> v(std::size_t(n) * std::size_t(n));
        for (int j = 0; j < n; j++) for (int i = 0; i < n; i++)
            v[std::size_t(j * n + i)] = (unsigned char)((1 - std::clamp(float(n) - std::hypot(float(n) - float(i) - .5f, float(n) - float(j) - .5f) + .5f, 0.f, 1.f)) * 255 + .5f);
        t = mask(n, n, v);
    }
    const float f = float(n);
    SDL_SetTextureColorModFloat(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaModFloat(t, c.a);
    const auto corner = [&](float px, float py, int flip) { const SDL_FRect to{px, py, f, f}; SDL_RenderTextureRotated(m_renderer, t, nullptr, &to, 0, nullptr, SDL_FlipMode(flip)); };
    corner(b.x0, b.y0, SDL_FLIP_NONE);
    corner(b.x1 - f, b.y0, SDL_FLIP_HORIZONTAL);
    corner(b.x0, b.y1 - f, SDL_FLIP_VERTICAL);
    corner(b.x1 - f, b.y1 - f, SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL);
}

void Canvas::glow(float cx, float cy, float rx, float ry, Colour c) {
    std::vector<SDL_Vertex> v{{{cx * m_scale, cy * m_scale}, {c.r, c.g, c.b, c.a}, {}}};
    std::vector<int> i;
    constexpr int kSides = 48, kRings = 8;
    for (int k = 1; k <= kRings; k++) for (int s = 0; s < kSides; s++) {
        const float t = float(k) / kRings, a = 2 * kPi * float(s) / kSides, fall = (1 - t) * (1 - t);
        v.push_back({{(cx + std::cos(a) * rx * t) * m_scale, (cy + std::sin(a) * ry * t) * m_scale}, {c.r, c.g, c.b, c.a * fall}, {}});
        const int here = 1 + (k - 1) * kSides + s, beside = 1 + (k - 1) * kSides + (s + 1) % kSides;
        if (k == 1) i.insert(i.end(), {0, here, beside});
        else i.insert(i.end(), {here - kSides, here, beside, here - kSides, beside, beside - kSides});
    }
    vertices(v, i);
}

// ---- text

const Canvas::Glyph* Canvas::glyph(Font f, int px, int index, int part) {
    const auto key = std::make_tuple(int(f), px, index, part);
    if (const auto it = m_glyphs.find(key); it != m_glyphs.end()) return &it->second;
    const Face& face = *m_faces[std::size_t(f)];
    const float s = stbtt_ScaleForMappingEmToPixels(&face.info, float(px));
    int x0, y0, x1, y1, advance, bearing;
    stbtt_GetGlyphHMetrics(&face.info, index, &advance, &bearing);
    stbtt_GetGlyphBitmapBoxSubpixel(&face.info, index, s, s, float(part) / 4, 0, &x0, &y0, &x1, &y1);
    const int w = x1 - x0, h = y1 - y0;
    Glyph g;
    g.advance = float(advance) * s;
    g.x = float(x0);
    g.y = float(y0);
    if (w > 0 && h > 0) {
        if (m_atlas_x + w + 1 > kAtlas) { m_atlas_x = 0; m_atlas_y += m_atlas_row + 1; m_atlas_row = 0; }
        if (m_atlas_y + h + 1 > kAtlas) {  // full: start again. What is already on its way to the screen is drawn first.
            SDL_FlushRenderer(m_renderer);
            m_glyphs.clear();
            m_atlas_x = m_atlas_y = m_atlas_row = 0;
        }
        std::vector<unsigned char> grey(std::size_t(w) * std::size_t(h));
        stbtt_MakeGlyphBitmapSubpixel(&face.info, grey.data(), w, h, w, s, s, float(part) / 4, 0, index);
        // With an empty edge, so that nothing of what was there before shows beside it.
        std::vector<Uint32> out(std::size_t(w + 1) * std::size_t(h + 1), 0x00ffffff);
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) out[std::size_t(j * (w + 1) + i)] = Uint32(grey[std::size_t(j * w + i)]) << 24 | 0xffffff;
        const SDL_Rect at{m_atlas_x, m_atlas_y, w + 1, h + 1};
        SDL_UpdateTexture(m_atlas, &at, out.data(), (w + 1) * 4);
        m_sent++;
        g.at = {float(m_atlas_x), float(m_atlas_y), float(w), float(h)};
        m_atlas_x += w + 1;
        m_atlas_row = std::max(m_atlas_row, h);
    }
    return &(m_glyphs[key] = g);
}

float Canvas::width(Font f, float size, std::string_view s) {
    const Face& face = *m_faces[std::size_t(f)];
    const float k = stbtt_ScaleForMappingEmToPixels(&face.info, size);
    float x = 0;
    int before = 0;
    for (std::size_t at = 0; at < s.size();) {
        const int index = stbtt_FindGlyphIndex(&face.info, int(next(s, at)));
        int advance, bearing;
        stbtt_GetGlyphHMetrics(&face.info, index, &advance, &bearing);
        if (before) x += float(stbtt_GetGlyphKernAdvance(&face.info, before, index)) * k;
        x += float(advance) * k;
        before = index;
    }
    return x;
}

float Canvas::text(Font f, float size, float x, float y, std::string_view s, Colour c, Align align, float most) {
    std::string cut;
    float w = width(f, size, s);
    if (most > 0 && w > most) {
        cut = s;
        while (!cut.empty() && width(f, size, cut + "\xe2\x80\xa6") > most) {
            do { cut.pop_back(); } while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xc0) == 0x80);
            if (!cut.empty() && static_cast<unsigned char>(cut.back()) >= 0xc0) cut.pop_back();
        }
        while (!cut.empty() && cut.back() == ' ') cut.pop_back();
        cut += "\xe2\x80\xa6";
        s = cut;
        w = width(f, size, s);
    }
    if (align == Align::Centre) x -= w / 2;
    if (align == Align::Right) x -= w;
    const Face& face = *m_faces[std::size_t(f)];
    const int px = std::max(1, int(std::lround(size * m_scale)));
    const float k = stbtt_ScaleForMappingEmToPixels(&face.info, size), line = std::round((y + size * face.cap / 2) * m_scale);
    int before = 0;
    for (std::size_t at = 0; at < s.size();) {
        const int index = stbtt_FindGlyphIndex(&face.info, int(next(s, at)));
        if (before) x += float(stbtt_GetGlyphKernAdvance(&face.info, before, index)) * k;
        const float where = x * m_scale, cell = std::floor(where * 4 + .5f) / 4, pen = std::floor(cell);
        const Glyph* g = glyph(f, px, index, int((cell - pen) * 4) & 3);
        if (g->at.w > 0) quad(m_atlas, pen + g->x, line + g->y, g->at.w, g->at.h, c, &g->at);
        x += g->advance / m_scale * (size * m_scale / float(px));
        before = index;
    }
    return w;
}

std::vector<std::string> Canvas::wrap(Font f, float size, std::string_view s, float most) {
    std::vector<std::string> out;
    std::string line;
    const auto word = [&](std::string w) {
        if (width(f, size, line.empty() ? w : line + " " + w) <= most) { line += (line.empty() ? "" : " ") + w; return; }
        if (!line.empty()) { out.push_back(line); line.clear(); }
        while (width(f, size, w) > most && w.size() > 1) {  // a path longer than the line
            std::size_t n = w.size() - 1;
            while (n > 1 && ((static_cast<unsigned char>(w[n]) & 0xc0) == 0x80 || width(f, size, std::string_view(w).substr(0, n)) > most)) n--;
            out.push_back(w.substr(0, n));
            w = w.substr(n);
        }
        line = w;
    };
    std::string w;
    for (const char c : s) {
        if (c == ' ' || c == '\n') {
            if (!w.empty()) word(w);
            w.clear();
            if (c == '\n') { out.push_back(line); line.clear(); }
        } else w += c;
    }
    if (!w.empty()) word(w);
    if (!line.empty()) out.push_back(line);
    return out;
}

float Canvas::paragraph(Font f, float size, float x, float y, std::string_view s, Colour c, float most, float step, int lines) {
    std::vector<std::string> all = wrap(f, size, s, most);
    if (lines && int(all.size()) > lines) {
        std::string rest = all[std::size_t(lines) - 1];
        for (std::size_t i = std::size_t(lines); i < all.size(); i++) rest += " " + all[i];
        all.resize(std::size_t(lines));
        all.back() = rest;
    }
    for (std::size_t i = 0; i < all.size(); i++) text(f, size, x, y + float(i) * step, all[i], c, Align::Left, most);
    return float(all.size()) * step;
}

// ---- icons

void Canvas::icon(const char* path, float x, float y, float size, Colour c, float grid, float thick) {
    const int n = std::max(1, int(std::lround(size * m_scale)));
    SDL_Texture*& t = m_masks["i" + std::to_string(n) + "," + std::to_string(int(thick * 100)) + path];
    if (!t) {
        const std::vector<Polyline> lines = flatten(path);
        const float k = float(n) / grid, half = thick * k / 2;
        std::vector<unsigned char> v(std::size_t(n) * std::size_t(n));
        for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) {
            const Point p{(float(i) + .5f) / k, (float(j) + .5f) / k};
            float near = 1e9f;
            for (const Polyline& l : lines) for (std::size_t q = 0; q + 1 < l.size() || (q == 0 && l.size() == 1); q++) near = std::min(near, distance(p, l[q], l[std::min(q + 1, l.size() - 1)]));
            v[std::size_t(j * n + i)] = (unsigned char)(std::clamp(half - near * k + .5f, 0.f, 1.f) * 255 + .5f);
        }
        t = mask(n, n, v);
    }
    if (t) quad(t, std::round(x * m_scale), std::round(y * m_scale), float(n), float(n), c);
}

void Canvas::fill(const std::vector<const char*>& paths, float x, float y, float height, Colour c, SDL_FRect view) {
    const float k = height * m_scale / view.h;
    const int w = std::max(1, int(std::ceil(view.w * k))), h = std::max(1, int(std::ceil(view.h * k)));
    SDL_Texture*& t = m_masks["f" + std::to_string(h) + "," + std::to_string(std::size_t(paths.size())) + paths[0]];
    if (!t) {
        std::vector<stbtt_vertex> v;
        for (const char* d : paths) for (const Polyline& l : flatten(d)) for (std::size_t i = 0; i < l.size(); i++) {
            stbtt_vertex q{};
            q.type = i ? STBTT_vline : STBTT_vmove;
            // The logo's units: a tenth of a point, y up (Logo.svelte's transform).
            q.x = short(std::lround((l[i].x * .1f - view.x) * 20));
            q.y = short(std::lround((768 - l[i].y * .1f - view.y) * 20));
            v.push_back(q);
        }
        std::vector<unsigned char> grey(std::size_t(w) * std::size_t(h));
        stbtt__bitmap b{w, h, w, grey.data()};
        stbtt_Rasterize(&b, .35f, v.data(), int(v.size()), k / 20, k / 20, 0, 0, 0, 0, 0, nullptr);
        t = mask(w, h, grey);
    }
    if (t) quad(t, std::round(x * m_scale), std::round(y * m_scale), float(w), float(h), c);
}
