// Drawing for a television: shapes, icons and text at the screen's own size, whatever it is, laid out on 1920 x 1080.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <SDL3/SDL.h>

#include <map>
#include <string>
#include <string_view>
#include <vector>

struct Colour {
    float r = 0, g = 0, b = 0, a = 1;
    static constexpr Colour hex(unsigned v, float a = 1) { return {float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255, a}; }
    constexpr Colour alpha(float x) const { return {r, g, b, a * x}; }
    constexpr Colour mix(Colour o, float t) const { return {r + (o.r - r) * t, g + (o.g - g) * t, b + (o.b - b) * t, a + (o.a - a) * t}; }  // t of `o`
};

enum class Font { Regular, Medium, SemiBold, Name };  // Name: Audiowide, a game's name on its tile
enum class Align { Left, Centre, Right };

class Canvas {
public:
    static constexpr float kWidth = 1920, kHeight = 1080;
    bool open(SDL_Renderer* renderer, const std::string& fonts, std::string& error);
    ~Canvas();
    void begin(Colour back);
    void present() { SDL_RenderPresent(m_renderer); }
    // How many pictures (letters, icons) were sent to the graphics chip since it was last asked. One sent in the middle of a
    // frame costs what was drawn before it, on the PS5: such a frame is drawn again, not shown.
    int take_sent() { const int n = m_sent; m_sent = 0; return n; }

    void rect(float x, float y, float w, float h, Colour c);
    void round(float x, float y, float w, float h, float r, Colour c);
    void ring(float x, float y, float w, float h, float r, float thick, Colour c);  // a frame inside the box
    void gradient(float x, float y, float w, float h, Colour a, Colour b, bool down);
    void round_gradient(float x, float y, float w, float h, float r, Colour top, Colour bottom);
    // Covers what lies outside a box's rounded corners with the colour behind it.
    void corners(float x, float y, float w, float h, float r, Colour behind);
    void glow(float cx, float cy, float rx, float ry, Colour c);  // fades to nothing at its edge
    void clip(const SDL_FRect* box);

    // One line of text, `y` the middle of its capitals. Returns its width. `most`: cut with an ellipsis there.
    float text(Font f, float size, float x, float y, std::string_view s, Colour c, Align align = Align::Left, float most = 0);
    float width(Font f, float size, std::string_view s);
    std::vector<std::string> wrap(Font f, float size, std::string_view s, float most);
    // Lines `step` apart, the first one's middle at y; returns the height they take.
    float paragraph(Font f, float size, float x, float y, std::string_view s, Colour c, float most, float step, int lines = 0);

    // An SVG path drawn as a line `thick` of its grid's units wide, or filled, in a box of side `size`.
    void icon(const char* path, float x, float y, float size, Colour c, float grid = 24, float thick = 1.8f);
    void fill(const std::vector<const char*>& paths, float x, float y, float height, Colour c, SDL_FRect view);  // y up, as the logo's

    // A PNG of the app's art folder, or of the one its launcher fetched, all of the box covered (the picture's `across`, 0 to 1, kept in view where it is cut).
    // `turn`: degrees, about its middle. False when there is none (the public builds bring none, src/art.h): its caller draws its own.
    bool picture(const std::string& name, float x, float y, float w, float h, float alpha = 1, float across = .5f, float turn = 0);

    void more_pictures(const std::string& folder) { m_art_more = folder + "/"; }
    void look_again();  // for pictures that were not there

    float scale() const { return m_scale; }

private:
    struct Face;
    struct Glyph { SDL_FRect at{}; float x = 0, y = 0, advance = 0; };
    const Glyph* glyph(Font f, int px, int index, int part);
    SDL_Texture* mask(int w, int h, const std::vector<unsigned char>& coverage);
    void quad(SDL_Texture* t, float x, float y, float w, float h, Colour c, const SDL_FRect* from = nullptr, float turn = 0);
    void vertices(const std::vector<SDL_Vertex>& v, const std::vector<int>& i);
    SDL_Renderer* m_renderer = nullptr;
    int m_sent = 0;
    float m_scale = 1;
    std::vector<Face*> m_faces;
    SDL_Texture* m_atlas = nullptr;
    int m_atlas_x = 0, m_atlas_y = 0, m_atlas_row = 0;
    std::map<std::tuple<int, int, int, int>, Glyph> m_glyphs;
    std::map<std::string, SDL_Texture*> m_masks, m_pictures;
    std::string m_art, m_art_more;
};
