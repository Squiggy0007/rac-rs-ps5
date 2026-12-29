// The launcher's program: the window, the controller and the keyboard. SPDX-License-Identifier: GPL-3.0-or-later
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdlib>
#include <cstring>
#include <string>

#include "app.h"
#include "host.h"

namespace {

void say(const std::string& s) { host_log(s.c_str()); }

Key of_button(int b) {
    switch (b) {
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return Key::Up;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Key::Down;
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Key::Left;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Key::Right;
        case SDL_GAMEPAD_BUTTON_SOUTH: return Key::Ok;
        case SDL_GAMEPAD_BUTTON_EAST: return Key::Back;
        case SDL_GAMEPAD_BUTTON_WEST: return Key::Square;
        case SDL_GAMEPAD_BUTTON_NORTH: return Key::Triangle;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return Key::L1;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return Key::R1;
        case SDL_GAMEPAD_BUTTON_START: return Key::Options;
        default: return Key::None;
    }
}

Key of_key(SDL_Keycode k) {
    switch (k) {
        case SDLK_UP: return Key::Up;
        case SDLK_DOWN: return Key::Down;
        case SDLK_LEFT: return Key::Left;
        case SDLK_RIGHT: return Key::Right;
        case SDLK_RETURN: return Key::Ok;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: return Key::Back;
        case SDLK_SPACE: return Key::Square;
        case SDLK_Q: return Key::L1;
        case SDLK_E: return Key::R1;
        case SDLK_TAB: return Key::Options;
        default: return Key::None;
    }
}

// A direction held goes on by itself.
struct Repeat {
    Key held = Key::None;
    double next = 0;
    void press(Key k, double now) { held = k; next = now + .38; }
    Key due(double now) { if (held == Key::None || now < next) return Key::None; next = now + .085; return held; }
};
bool direction(Key k) { return k == Key::Up || k == Key::Down || k == Key::Left || k == Key::Right; }

#ifndef OPENRAC_PS5
// For tests: RACRS_LAUNCHER_KEYS="wait:1 down ok shot:/tmp/a.bmp quit" does each in turn.
struct Script {
    std::string left = std::getenv("RACRS_LAUNCHER_KEYS") ? std::getenv("RACRS_LAUNCHER_KEYS") : "";
    double until = 0;
    std::string next(double now) {
        if (now < until) return "";
        const std::size_t from = left.find_first_not_of(' ');
        if (from == std::string::npos) return "";
        const std::size_t to = std::min(left.find(' ', from), left.size());
        std::string word = left.substr(from, to - from);
        left = left.substr(to);
        until = now + .12;
        if (word.compare(0, 5, "wait:") == 0) { until = now + std::strtod(word.c_str() + 5, nullptr); return ""; }
        return word;
    }
};
Key of_word(const std::string& w) {
    constexpr std::pair<const char*, Key> all[] = {{"up", Key::Up}, {"down", Key::Down}, {"left", Key::Left}, {"right", Key::Right}, {"ok", Key::Ok}, {"back", Key::Back}, {"square", Key::Square}, {"triangle", Key::Triangle}, {"l1", Key::L1}, {"r1", Key::R1}, {"options", Key::Options}};
    for (const auto& [n, k] : all) if (w == n) return k;
    return Key::None;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    SDL_SetAppMetadata("RAC-RS", nullptr, "rac-rs.ps5.launcher");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) { say(std::string("SDL could not start: ") + SDL_GetError()); return 1; }
    int w = 1920, h = 1080;
    if (const char* s = std::getenv("RACRS_LAUNCHER_SIZE")) SDL_sscanf(s, "%dx%d", &w, &h);
    SDL_Window* window = SDL_CreateWindow("RAC-RS", w, h, std::getenv("RACRS_LAUNCHER_SIZE") ? 0 : SDL_WINDOW_FULLSCREEN);
    SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    if (!renderer) {
        const std::string why = std::string("no window: ") + SDL_GetError();
        say(why);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "RAC-RS", why.c_str(), nullptr);
        return 1;
    }
    SDL_SetRenderVSync(renderer, 1);
    SDL_HideCursor();
    say(std::string("launcher: drawn with ") + SDL_GetRendererName(renderer));

    Library library({host_data_root(), host_app_root()});
    std::string error;
    int result = 0;
    {
        Canvas canvas;
        if (!library.load(error) || !canvas.open(renderer, std::string(host_app_root()) + "/launcher", error)) {
            say(error);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "RAC-RS", error.c_str(), window);
            result = 1;
        } else {
            App app(library, canvas);
            Repeat repeat;
#ifndef OPENRAC_PS5
            Script script;
#endif
            Key stick = Key::None;
            for (bool open = true; open;) {
                const double now = now_seconds();
                const auto press = [&](Key k) { if (k == Key::None) return; app.key(k); if (direction(k)) repeat.press(k, now); };
                const auto release = [&](Key k) { if (repeat.held == k) repeat.held = Key::None; };
                SDL_Event e;
                while (SDL_PollEvent(&e)) {
                    switch (e.type) {
                        case SDL_EVENT_QUIT: open = false; break;
                        case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); break;
                        case SDL_EVENT_GAMEPAD_REMOVED: if (SDL_Gamepad* g = SDL_GetGamepadFromID(e.gdevice.which)) SDL_CloseGamepad(g); repeat.held = Key::None; break;
                        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: press(of_button(e.gbutton.button)); break;
                        case SDL_EVENT_GAMEPAD_BUTTON_UP: release(of_button(e.gbutton.button)); break;
                        case SDL_EVENT_KEY_DOWN: if (!e.key.repeat) press(of_key(e.key.key)); break;
                        case SDL_EVENT_KEY_UP: release(of_key(e.key.key)); break;
                        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
                            if (e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTY) break;
                            SDL_Gamepad* g = SDL_GetGamepadFromID(e.gaxis.which);
                            const int x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY), far = std::max(std::abs(x), std::abs(y));
                            const Key k = far < (stick == Key::None ? 20000 : 13000) ? Key::None : std::abs(x) > std::abs(y) ? (x < 0 ? Key::Left : Key::Right) : (y < 0 ? Key::Up : Key::Down);
                            if (k != stick) { release(stick); stick = k; press(k); }
                            break;
                        }
                        default: break;
                    }
                }
                if (const Key k = repeat.due(now); k != Key::None) app.key(k);
#ifndef OPENRAC_PS5
                std::string shot;
                if (const std::string word = script.next(now); !word.empty()) {
                    if (word == "quit") open = false;
                    else if (word.compare(0, 5, "shot:") == 0) shot = word.substr(5);
                    else app.key(of_word(word));
                }
#endif
                app.draw(now);
#ifndef OPENRAC_PS5
                if (!shot.empty()) {
                    app.draw(now);
                    if (SDL_Surface* s = SDL_RenderReadPixels(renderer, nullptr)) { SDL_SaveBMP(s, shot.c_str()); SDL_DestroySurface(s); }
                }
#endif
                if (app.quit()) open = false;
                // Nothing moves: most of the processor is for the work going on.
                if (app.still()) SDL_Delay(40);
            }
        }
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}
