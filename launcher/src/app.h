// The launcher: its pages and what the controller does on them. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <thread>
#include <functional>
#include <memory>

#include "draw.h"
#include "jobs.h"
#include "update.h"

enum class Key { None, Up, Down, Left, Right, Ok, Back, Square, Triangle, L1, R1, Options };

// What a player can do with a game now.
struct GameState {
    const Game* game = nullptr;
    const Image* image = nullptr;  // the disc image it plays from, or the nearest thing to one
    enum class Kind { Later, Removed, NoDisc, Play } kind = Kind::Later;
    enum class Tone { Ok, Warn, Info } tone = Tone::Info;
    std::string label, hint, status, print, crash;
    const char* icon = nullptr;
    bool primary = false, disabled = false;
};

class App {
public:
    App(Library& library, Canvas& canvas);
    ~App();
    void key(Key k);
    void draw(double now);
    void paint(double now);
    bool quit() const { return m_quit; }
    bool still() const;  // nothing moves: it need not be drawn at the screen's rate

private:
    enum class Page { Games, Settings, Licences, Folders };
    struct Item { std::string id; SDL_FRect at; int zone; std::function<void()> ok, square; std::function<void(int)> turn; };
    struct Button { std::string label; std::function<void()> run; bool primary = false, danger = false; };
    struct Dialog { std::string title, text; std::vector<Button> buttons; bool list = false; };

    void look();       // for disc images, on a thread
    void refresh();
    GameState state_of(const Game& g) const;
    GameState& here() { return m_states[std::size_t(m_game)]; }
    std::string new_crash(const Game& g) const;
    void ended();      // a job is over
    bool wait_for_job();

    void main_action();
    void play();
    void remove_game(bool with_disc);
    void more();
    void texture_packs();
    void ask(std::string title, std::string text, std::vector<Button> buttons, bool list = false);
    void toast(std::string text, bool bad = false);
    void look_for_update(bool asked);  // on a thread; asked: the player did, and is told either way
    void get_update();
    void get_art();  // on a thread, quietly: what is missing
    void go(Page p);
    void pick(int game);

    // drawing
    void header();
    void hints();
    void rail();
    void games_page();
    void settings_page();
    void licences_page();
    void folders_page();
    void open_folder(const std::string& path);  // "": the drives
    void up();
    void dialog();
    float job_strip(float x, float y, float w, const JobView& j);
    float notice(float x, float y, float w, const std::string& text, bool bad, float room = 0);
    void panel(float x, float y, float w, float h, bool lit = false);
    bool item(const std::string& id, SDL_FRect at, std::function<void()> ok, std::function<void()> square = {}, std::function<void(int)> turn = {});
    void focus_ring(const std::string& id, SDL_FRect at, float r);
    float button(const std::string& id, float x, float y, const std::string& label, const char* icon, std::function<void()> run, int look, float h = 60, float w = 0);  // look: 0 plain, 1 gold, 2 danger, 3 off, 4 off for a moment
    void chip(float x, float y, const std::string& text, Colour c, Align align = Align::Left);
    void head(float x, float& y, const std::string& title, const std::string& crumb);
    void begin_scroll(float top, float bottom);
    void end_scroll(float y);
    void keep_in_view(float height, float room);

    void move(Key k);
    int zone() const { return m_dialog ? 2 : m_zone; }
    const Item* focused() const;

    Library& m_library;
    Canvas& c;
    Jobs m_jobs;
    bool m_quit = false;
    std::thread m_sweeper;
    std::atomic<bool> m_leaving{false};
    // updates: this app, and the newest there is
    update::Release m_here, m_new;
    std::string m_channel, m_update_error;
    bool m_update_known = false, m_update_asked = false, m_replaced = false;
    std::thread m_checker;
    std::atomic<int> m_checking{0};  // 1: on its thread; 2: done, to be read
    update::Release m_checked;
    std::string m_checked_error;
    // the games' pictures (art.h)
    bool m_art_wanted = true, m_art_all = false;
    double m_art_looked = -100;
    std::thread m_artist;
    std::atomic<int> m_art_came{0};
    std::atomic<bool> m_art_busy{false}, m_art_stop{false};
    int m_art_seen = 0;

    Page m_page = Page::Games;
    int m_game = 0;
    std::vector<GameState> m_states;
    std::vector<Image> m_found, m_seen;
    std::thread m_finder;
    std::atomic<int> m_looking{0};  // 1: on its thread; 2: done, to be read
    std::atomic<bool> m_looked_once{false};
    std::uint64_t m_free = 0;
    std::string m_folder;             // the one the Folders page shows
    std::vector<std::string> m_inside;
    int m_inside_images = 0;
    int m_seen_jobs = 0;
    struct DiscPose { float turn, size, right, shown; };  // degrees, of its own size, to the right, how clear
    struct DiscMove { DiscPose from, to; double start; int want; };
    DiscPose pose(std::size_t n, bool picked);
    std::vector<DiscMove> m_discs;
    double m_looked = -100, m_now = 0, m_moved = 0, m_opened = 0;
    bool m_details = false;

    // focus: what the last frame drew, and where the player is in it
    std::vector<Item> m_items, m_before;
    std::vector<SDL_FRect> m_panels;  // drawn in this frame
    std::map<std::string, std::string> m_focus;  // by page and zone
    int m_zone = 0;                              // 0: the games' list, 1: the page
    std::string focus_key(int zone) const;
    std::string& focus() { return m_focus[focus_key(zone())]; }
    float m_scroll = 0, m_scroll_to = 0, m_top = 0, m_bottom = 0;
    std::unique_ptr<Dialog> m_dialog;
    std::string m_toast;
    bool m_toast_bad = false;
    double m_toast_until = 0;
};
