// SPDX-License-Identifier: GPL-3.0-or-later
// The look and the controller's ways are those of the OpenRAC PS5 port's launcher, which follows OpenRAC's own.
#include "app.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#include "art.h"
#include "host.h"
#include "install.h"
#include "packs.h"

namespace {

// app.css's colours.
constexpr Colour kInk = Colour::hex(0x191919), kDeep = Colour::hex(0x121212), kPanel = Colour::hex(0x24221e), kPanelHi = Colour::hex(0x2c2a26), kRail = Colour::hex(0x131313);
constexpr Colour kAmber = Colour::hex(0xf5c040), kGold = Colour::hex(0xffe08f), kText = Colour::hex(0xe6e6eb), kBody = Colour::hex(0xcacad3), kSoft = Colour::hex(0xb4b4bf), kDim = Colour::hex(0x8b8b98);
constexpr Colour kBarTop = Colour::hex(0xe5a013), kBarBottom = Colour::hex(0xcd8300), kBarInk = Colour::hex(0x1b1206), kControl = Colour::hex(0x2e2c28), kControlHi = Colour::hex(0x363430);
constexpr Colour kOk = Colour::hex(0x8fd694), kErr = Colour::hex(0xff8a7a), kLine = Colour::hex(0xffffff, .09f);
constexpr Colour kOn = kInk.mix(kAmber, .22f);

struct Look { Colour from, to, glow; };  // themes.ts, palettes.json (accents)
Look look_of(const std::string& game) {
    if (game == "rac1") return {Colour::hex(0x3c7a3a), Colour::hex(0x12331f), kAmber};
    if (game == "rac2") return {Colour::hex(0x7a4d1a), Colour::hex(0x2a1a0c), Colour::hex(0x31b6e8)};
    if (game == "rac3") return {Colour::hex(0x25514f), Colour::hex(0x0d1f24), Colour::hex(0xffd23f)};
    return {Colour::hex(0x2c2a26), Colour::hex(0x191919), kAmber};
}

// Icon.svelte's drawings.
constexpr const char* kPlay = "M7 4.5v15l12-7.5z";
constexpr const char* kDisc = "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 9.5a2.5 2.5 0 1 0 0 5 2.5 2.5 0 0 0 0-5z";
constexpr const char* kCheck = "M5 12.5l4.5 4.5L19 7.5";
constexpr const char* kNext = "M10 6l6 6-6 6";
constexpr const char* kArrow = "M14 6l-6 6 6 6";
constexpr const char* kWarn = "M12 4l9 16H3zM12 10v4.5M12 17.2v.3";
constexpr const char* kInfo = "M12 3a9 9 0 1 0 0 18 9 9 0 0 0 0-18zM12 11v6M12 7.6v.3";
constexpr const char* kDownload = "M12 4v11M7.5 11L12 15.5 16.5 11M5 19.5h14";
constexpr const char* kRefresh = "M20 11a8 8 0 0 0-14.7-4.3L4 8.5M4 4v4.5h4.5M4 13a8 8 0 0 0 14.7 4.3l1.3-1.8M20 20v-4.5h-4.5";
constexpr const char* kMore = "M5 11a1 1 0 1 0 0 2 1 1 0 0 0 0-2zM12 11a1 1 0 1 0 0 2 1 1 0 0 0 0-2zM19 11a1 1 0 1 0 0 2 1 1 0 0 0 0-2z";
constexpr const char* kTrash = "M4 7h16M9 7V4.5h6V7M6.5 7l1 12.5h9l1-12.5M10 11v5M14 11v5";
constexpr const char* kFolder = "M3 6.5A1.5 1.5 0 0 1 4.5 5H9l2 2.5h8.5A1.5 1.5 0 0 1 21 9v8.5a1.5 1.5 0 0 1-1.5 1.5h-15A1.5 1.5 0 0 1 3 17.5z";
constexpr const char* kLibrary = "M4 4h4v16H4zM10 4h4v16h-4zM15.5 5.2l3.8-1 4 15.4-3.8 1z";
constexpr const char* kGear = "M12 8.5a3.5 3.5 0 1 0 0 7 3.5 3.5 0 0 0 0-7zM19 12l2-1.2-1.6-3.6-2.3.4-1.4-1.4.4-2.3L12.5 2.3 11.3 4.3h-.6L9.5 2.3 5.9 3.9l.4 2.3-1.4 1.4-2.3-.4L1 10.8 3 12l-2 1.2 1.6 3.6 2.3-.4 1.4 1.4-.4 2.3 3.6 1.6 1.2-2h.6l1.2 2 3.6-1.6-.4-2.3 1.4-1.4 2.3.4 1.6-3.6z";
constexpr const char* kBook = "M5 4.5h5.5A2.5 2.5 0 0 1 13 7v13a2 2 0 0 0-2-2H5zM19 4.5h-3.5A2.5 2.5 0 0 0 13 7v13a2 2 0 0 1 2-2h4z";

constexpr float kHeader = 104, kFoot = 1016, kRailWidth = 430, kLeft = 486, kRight = 1864, kWide = kRight - kLeft;

std::string day(const std::string& iso) { int a, b, d; char t[40] = {}; if (std::sscanf(iso.c_str(), "%d-%d-%d", &a, &b, &d) == 3) std::snprintf(t, sizeof t, " \xc2\xb7 %d/%d/%d", b, d, a); return t; }
std::string short_title(const std::string& t) { const std::size_t at = t.find(": "); return at == std::string::npos ? t : t.substr(at + 2); }

}  // namespace

App::App(Library& library, Canvas& canvas) : m_library(library), c(canvas) {
    const std::string last = library.value("game");
    for (std::size_t i = 0; i < library.games().size(); i++) if (library.games()[i].id == last) m_game = int(i);
    refresh();
    look();
    m_here = update::here(library.paths());
    m_channel = update::channel(library.paths());
    if (m_channel != "off") look_for_update(false);
    c.more_pictures(art::folder(library.paths()));
    m_art_wanted = art::wanted(library.paths());
    if (m_art_wanted) get_art();
    // What the last update moved aside (install.cpp).
    m_sweeper = std::thread([this] {
        const std::string title = install::title_of(m_library.paths()), places = host_app_places();
        for (std::size_t from = 0; from < places.size();) {
            const std::size_t to = std::min(places.find('\n', from), places.size());
            const std::string spare = places.substr(from, to - from) + "/" + title + "/" + install::kSpare;
            from = to + 1;
            if (!files::is_dir(spare)) continue;
            std::string error;
            const bool ok = files::remove_tree(spare, error, [this] {
                while (m_jobs.busy() && !m_leaving) std::this_thread::sleep_for(std::chrono::milliseconds(200));
                return !m_leaving;
            });
            host_log((spare + ": " + (ok ? "removed" : error)).c_str());
            if (m_leaving) return;
        }
    });
}

App::~App() {
    m_leaving = true;
    for (std::thread* t : {&m_checker, &m_artist, &m_sweeper, &m_finder}) if (t->joinable()) t->join();
}

// ---- what is there

void App::look() {
    if (m_looking) return;
    m_looked = m_now;
    m_looking = 1;
    m_finder = std::thread([this] { m_seen = m_library.images(); m_looked_once = true; m_looking = 2; });
}

void App::refresh() {
    m_free = host_free_space(m_library.paths().data.c_str());
    m_states.clear();
    for (const Game& g : m_library.games()) m_states.push_back(state_of(g));
}

namespace {
// Where a game keeps its saves, mods and logs: the first one beside the launcher's files, the others in a folder of their own.
std::string home(const Paths& p, const Game& g) { return g.id == "rac1" ? p.data : p.data + "/" + g.id; }
std::string crash_key(const Game& g) { return g.id == "rac1" ? "crash_seen" : "crash_seen_" + g.id; }
}  // namespace

// The game's crash report (crash.txt in its folder, written by ps5/shell/main.c), unless the player has put it away.
std::string App::new_crash(const Game& g) const {
    struct stat s;
    if (!m_library.has_program(g) || stat((home(m_library.paths(), g) + "/crash.txt").c_str(), &s) != 0) return "";
    const std::string at = std::to_string(static_cast<long long>(s.st_mtime));
    return m_library.value(crash_key(g)) == at ? "" : at;
}

GameState App::state_of(const Game& g) const {
    using K = GameState::Kind;
    using T = GameState::Tone;
    GameState s;
    s.game = &g;
    for (const Image& i : m_found) if (i.game == g.id && (!s.image || (i.good() && !s.image->good()))) s.image = &i;
    if (!g.discs.empty()) s.print = s.image ? s.image->disc->print : g.discs[0].print;
    if (!m_library.has_program(g)) {
        s.kind = K::Later;
        s.label = "Not playable yet";
        s.status = "Coming later";
        s.disabled = true;
        return s;
    }
    s.crash = new_crash(g);
    if (m_library.value("removed_" + g.id) == "1") {
        s.kind = K::Removed;
        s.label = "Install";
        s.icon = kDownload;
        s.status = "Not installed";
        s.hint = s.image && s.image->good() ? "Your disc image is here: this takes a moment." : "It needs your own disc image.";
        s.primary = true;
        return s;
    }
    if (!s.image || !s.image->good()) {
        s.kind = K::NoDisc;
        s.label = "Look again";
        s.icon = kRefresh;
        s.tone = T::Warn;
        s.status = !m_looked_once ? "Looking\xe2\x80\xa6" : s.image ? "Disc not usable" : "Needs your disc";
        if (s.image) s.hint = s.image->why.empty() ? "Your disc is the one for " + s.image->disc->region + ". Only the United States disc plays so far." : "The disc image is " + s.image->why + ".";
        else s.hint = m_looked_once ? "No disc image of this game was found." : "";
        return s;
    }
    s.kind = K::Play;
    s.icon = kPlay;
    s.label = "Play";
    s.primary = true;
    s.status = s.crash.empty() ? "Ready to play" : "Crashed last time";
    s.tone = s.crash.empty() ? T::Ok : T::Warn;
    return s;
}

// ---- doing

void App::pick(int game) {
    if (game == m_game) return;
    m_game = game;
    m_scroll = m_scroll_to = 0;
    m_opened = m_now;
    std::string error;
    m_library.set_value("game", here().game->id, error);
}

bool App::wait_for_job() {
    if (!m_jobs.busy()) return false;
    toast("Wait until \"" + m_jobs.view().title + "\" is done, or stop it.", true);
    return true;
}

void App::play() {
    if (wait_for_job()) return;
    const GameState& s = here();
    const std::vector<std::string> args{"--disc", s.image->path, "--meter", m_library.value("meter", "on"), "--build", m_here.build.empty() ? "?" : m_here.build};
    std::vector<const char*> argv;
    for (const std::string& a : args) argv.push_back(a.c_str());
    host_log(("play " + s.game->id + " from " + s.image->path).c_str());
    const int e = host_play(s.game->program.c_str(), int(argv.size()), argv.data());
    char t[64];
    std::snprintf(t, sizeof t, "The game could not be started (0x%08x).", unsigned(e));
    toast(t, true);
}

void App::main_action() {
    GameState& s = here();
    switch (s.kind) {
        case GameState::Kind::Play: play(); break;
        case GameState::Kind::NoDisc: look(); toast("Looking for disc images."); break;
        case GameState::Kind::Removed: {
            std::string error;
            if (!m_library.set_value("removed_" + s.game->id, "0", error)) { toast(error, true); break; }
            const std::string title = s.game->title;
            refresh();
            toast(here().kind == GameState::Kind::Play ? title + " is installed." : "Now it needs your disc image.");
            break;
        }
        default: break;
    }
}

void App::remove_game(bool with_disc) {
    const GameState& s = here();
    std::string error;
    if (with_disc && s.image && s.image->own && std::remove(s.image->path.c_str()) != 0) { toast("The disc image could not be deleted.", true); return; }
    if (!m_library.set_value("removed_" + s.game->id, "1", error)) { toast(error, true); return; }
    toast(s.game->title + " is removed. Your saves are kept.");
    refresh();
    look();
}

void App::more() {
    const GameState& s = here();
    std::vector<Button> b;
    std::string text = std::to_string(s.game->year);
    if (s.image) text += ", " + s.image->disc->region + ", " + s.image->serial + "\nDisc image: " + s.image->path;
    if (s.kind == GameState::Kind::Play || s.kind == GameState::Kind::NoDisc) {
        b.push_back({"Remove this game", [this] {
            const GameState& now = here();
            const bool own = now.image && now.image->own;
            std::vector<Button> how;
            how.push_back({"Remove", [this] { remove_game(false); }, false, true});
            if (own) how.push_back({"Remove, and delete the disc image", [this] { remove_game(true); }, false, true});
            how.push_back({"Cancel", [] {}, true});
            ask("Remove " + short_title(now.game->title) + "?", std::string("The game can be installed again any time, and your saves stay.") +
                (own ? " Its disc image takes " + size_text(now.image->size) + "; it can stay for the next time, or go too." : now.image ? " Its disc image stays where it is." : ""), std::move(how));
        }, false, true});
    }
    if (s.kind != GameState::Kind::Later) b.push_back({"Texture packs", [this] { texture_packs(); }});
    b.push_back({"Look for disc images", [this] { look(); toast("Looking for disc images."); }});
    b.push_back({"Close", [] {}});
    ask(s.game->title, text, std::move(b), true);
}

// PCSX2 texture packs of the game at hand: what is installed, and archives that could be.
void App::texture_packs() {
    const Game& g = *here().game;
    const Paths paths = m_library.paths();
    files::make_dirs(packs::folder(paths));
    std::vector<Button> b;
    std::string error;
    const auto have = packs::installed(paths, g.id);
    for (const packs::Pack& p : have) b.push_back({p.name + (p.on ? ": on" : ": off"), [this, paths, id = g.id, p] {
        ask(p.name, "A change shows the next time the game is started.", {{p.on ? "Turn it off" : "Turn it on", [this, paths, id, p] {
            std::string why;
            if (!packs::set_on(paths, id, p.id, !p.on, why)) toast(why, true);
            else toast(p.name + (p.on ? " is off." : " is on."));
        }, true}, {"Delete it", [this, paths, id, p] {
            if (wait_for_job()) return;
            m_jobs.start("pack-remove", "Deleting " + p.name, {Step{"Deleting", 0, [paths, id, p](const auto& line, const auto&) { std::string why; if (packs::remove(paths, id, p.id, why)) return 0; line("error: " + why); return 1; }}});
        }, false, true}, {"Cancel", [] {}}});
    }});
    for (const packs::Archive& a : packs::archives(m_library)) if (a.game.empty() || a.game == g.id) b.push_back({"Install " + a.name + " (" + size_text(a.size) + ")", [this, paths, id = g.id, a] {
        if (wait_for_job()) return;
        m_details = false;
        m_jobs.start("pack", a.name, {Step{"Unpacking the texture pack", 0, [paths, id, a](const auto& line, const auto& go_on) { return packs::install(paths, id, a.path, line, go_on); }}});
        go(Page::Settings);
    }});
    b.push_back({"Close", [] {}});
    ask("Texture packs", have.empty() && b.size() == 1 ? "No pack was found. Put a pack made for PCSX2, as a .7z or .zip file, into " + packs::folder(paths) + " or on a USB drive, and open this again."
        : "Packs made for PCSX2, as .7z or .zip files in " + packs::folder(paths) + " or on a USB drive.", std::move(b), true);
}

void App::ended() {
    const JobView j = m_jobs.view();
    refresh();
    if (j.state == JobView::State::Done && j.kind == "update") {
        m_replaced = true;
        ask("The update is ready", "RAC-RS starts again with the new version.", {{"Restart now", [this] {
            const int e = host_restart();
            char t[90];
            std::snprintf(t, sizeof t, "Close RAC-RS and open it again (0x%08x).", unsigned(e));
            toast(t, true);
        }, true}});
    }
    if (j.state == JobView::State::Done && j.kind == "pack") toast("The texture pack is installed and on. You can delete the archive now.");
    if (j.state == JobView::State::Done && j.kind == "pack-remove") toast("The texture pack is deleted.");
    if (j.state == JobView::State::Stopped && j.kind == "pack") toast("Stopped. Nothing was changed.");
    else if (j.state == JobView::State::Stopped) toast("Stopped. What is downloaded is kept for the next try.");
    if (j.state != JobView::State::Failed) m_jobs.forget();
}

// ---- updates

void App::get_update() {
    if (wait_for_job()) return;
    const update::Release r = m_new;
    std::string words = "RAC-RS " + r.racrs + ", " + size_text(r.size) + " to download. Your games, saves and settings stay as they are.";
    if (!r.notes.empty()) words += "\n";
    for (const std::string& n : r.notes) words += "\n\xe2\x80\xa2 " + n;
    ask("Update to build " + r.build, words, {{"Update", [this, r] {
        const Paths paths = m_library.paths();
        const std::uint64_t free = host_free_space(paths.data.c_str());
        if (free && free < r.size * 5) { toast("The update needs about " + size_text(r.size * 5) + " free.", true); return; }
        const std::string zip = paths.data + "/launcher/update.zip";
        Step get{"Downloading build " + r.build, r.size, [paths, r, zip](const auto& line, const auto& go_on) {
            std::string error;
            double last = 0;
            const auto at = [&](std::uint64_t n) { if (const double now = now_seconds(); now - last > .25) { last = now; line("launcher-copied: " + std::to_string(n)); } };
            if (update::download(paths, r, zip, go_on, at, error)) { line("downloaded and checked"); return 0; }
            line("error: " + error);
            return 1;
        }};
        Step put{"Unpacking and checking", 0, [paths, zip](const auto& line, const auto& go_on) { return install::run(zip, paths.app, install::title_of(paths), host_app_places(), line, go_on); }};
        m_details = false;
        m_jobs.start("update", "Update to build " + r.build, {std::move(get), std::move(put)});
        go(Page::Settings);
    }, true}, {"Not now", [] {}}});
}

void App::look_for_update(bool asked) {
    m_update_asked = asked;
    if (m_checking || m_jobs.busy() || m_here.build.empty()) return;
    if (m_checker.joinable()) m_checker.join();
    m_checking = 1;
    m_checker = std::thread([this, channel = m_channel == "off" ? std::string("latest") : m_channel] {
        m_checked = update::newest(m_library.paths(), channel, [this] { return !m_leaving; }, m_checked_error);
        host_log(("updates, " + channel + ": " + (m_checked.build.empty() ? m_checked_error.empty() ? "nothing published" : m_checked_error : "build " + m_checked.build)).c_str());
        m_checking = 2;
    });
}

void App::get_art() {
    if (m_art_busy) return;
    if (m_artist.joinable()) m_artist.join();
    m_art_stop = false;
    if (art::complete(m_library.paths())) return;
    m_art_busy = true;
    m_artist = std::thread([this] {
        std::string error;
        const int missing = art::fetch(m_library.paths(), [this] { return !m_leaving && !m_art_stop; }, [this] { m_art_came++; }, error);
        if (missing) host_log(("artwork: " + std::to_string(missing) + " not there yet, " + (error.empty() ? "stopped" : error)).c_str());
        m_art_busy = false;
    });
}

void App::toast(std::string text, bool bad) {
    m_toast = std::move(text);
    m_toast_bad = bad;
    m_toast_until = m_now + (bad ? 8 : 4);
}

void App::ask(std::string title, std::string text, std::vector<Button> buttons, bool list) {
    m_dialog = std::make_unique<Dialog>(Dialog{std::move(title), std::move(text), std::move(buttons), list});
    std::size_t first = 0;  // a question that deletes starts on the way out
    if (!list) for (std::size_t i = 0; i < m_dialog->buttons.size(); i++) if (m_dialog->buttons[0].danger && m_dialog->buttons[i].primary) first = i;
    m_focus[focus_key(2)] = "=" + std::to_string(first);
    m_opened = m_now;
}

void App::go(Page p) {
    if (p == m_page) return;
    m_page = p;
    m_scroll = m_scroll_to = 0;
    const bool with_rail = p == Page::Games;
    m_zone = with_rail && m_zone == 0 ? 0 : 1;
    m_opened = m_now;
    m_before.clear();
}

std::string App::focus_key(int zone) const { return zone == 0 ? "list" : zone == 2 ? "dialog" : "p" + std::to_string(int(m_page)); }

const App::Item* App::focused() const {
    const auto it = m_focus.find(focus_key(zone()));
    if (it == m_focus.end()) return nullptr;
    for (const Item& i : m_before) if (i.zone == zone() && i.id == it->second) return &i;
    return nullptr;
}

void App::move(Key k) {
    const Item* from = focused();
    if (!from) {  // the first one there is
        for (const Item& i : m_before) if (i.zone == zone()) { focus() = i.id; return; }
        return;
    }
    if (from->turn && (k == Key::Left || k == Key::Right)) { from->turn(k == Key::Right ? 1 : -1); return; }
    const float x = from->at.x + from->at.w / 2, y = from->at.y + from->at.h / 2;
    const Item* best = nullptr;
    float least = 1e9f;
    for (const Item& i : m_before) {
        if (i.zone != zone() || i.id == from->id) continue;
        const float dx = i.at.x + i.at.w / 2 - x, dy = i.at.y + i.at.h / 2 - y;
        const bool across = k == Key::Left || k == Key::Right;
        const float ahead = k == Key::Left ? -dx : k == Key::Right ? dx : k == Key::Up ? -dy : dy;
        // How far apart they are the other way: nothing while they overlap.
        const float gap = across ? std::max(0.f, std::fabs(dy) - (i.at.h + from->at.h) / 2) : std::max(0.f, std::fabs(dx) - (i.at.w + from->at.w) / 2);
        if (ahead <= 4 || (across && gap > 0)) continue;
        const float cost = ahead + gap * 3 + (across ? std::fabs(dy) : std::fabs(i.at.x - from->at.x)) * .05f;
        if (cost < least) { least = cost; best = &i; }
    }
    const bool with_rail = m_page == Page::Games;
    if (best) {
        focus() = best->id;
        if (m_zone == 0 && !m_dialog) pick(std::atoi(best->id.c_str() + 1));
    } else if (!m_dialog && k == Key::Right && m_zone == 0) { m_zone = 1; if (!focused()) for (const Item& i : m_before) if (i.zone == 1) { focus() = i.id; break; } if (!focused()) m_zone = 0; }
    else if (!m_dialog && k == Key::Left && m_zone == 1 && with_rail) m_zone = 0;
    m_moved = m_now;
}

void App::key(Key k) {
    m_moved = m_now;
    switch (k) {
        case Key::Up: case Key::Down: case Key::Left: case Key::Right: move(k); break;
        case Key::Ok:
            if (m_zone == 0 && !m_dialog) { move(Key::Right); if (m_page == Page::Games && m_zone == 1) m_focus[focus_key(1)] = "main"; break; }
            if (const Item* i = focused(); i && i->ok) { const auto run = i->ok; run(); }
            break;
        case Key::Square:
            if (const Item* i = focused(); i && i->square) { const auto run = i->square; run(); }
            break;
        case Key::Back:
            if (m_dialog) m_dialog.reset();
            else if (m_page == Page::Licences) go(Page::Settings);
            else if (m_page == Page::Folders) up();
            else if (m_page == Page::Settings) go(Page::Games);
            else if (m_zone == 1) m_zone = 0;
            break;
        case Key::L1: case Key::R1: {
            if (m_dialog) break;
            go(m_page == Page::Games ? Page::Settings : Page::Games);
            break;
        }
        case Key::Options: if (!m_dialog && m_page == Page::Games) more(); break;
        default: break;
    }
}

bool App::still() const { return m_now - m_moved > 2 && m_now - m_opened > 2 && std::fabs(m_scroll - m_scroll_to) < .5f; }

bool App::item(const std::string& id, SDL_FRect at, std::function<void()> ok, std::function<void()> square, std::function<void(int)> turn) {
    const int z = m_dialog && id[0] == '=' ? 2 : id[0] == 'g' && at.x < kRailWidth ? 0 : 1;
    m_items.push_back({id, at, z, std::move(ok), std::move(square), std::move(turn)});
    std::string& f = m_focus[focus_key(z)];
    if (f.empty()) f = id;
    return z == zone() && f == id;
}

void App::focus_ring(const std::string& id, SDL_FRect a, float r) {
    const int z = m_dialog && id[0] == '=' ? 2 : id[0] == 'g' && a.x < kRailWidth ? 0 : 1;
    const auto it = m_focus.find(focus_key(z));
    if (z == zone() && it != m_focus.end() && it->second == id) c.ring(a.x - 6, a.y - 6, a.w + 12, a.h + 12, r + 6, 3, kAmber);
}

void App::panel(float x, float y, float w, float h, bool lit) { m_panels.push_back({x, y, w, h}); c.round(x, y, w, h, 12, lit ? kPanelHi : kPanel); }

float App::button(const std::string& id, float x, float y, const std::string& label, const char* icon, std::function<void()> run, int style, float h, float w) {
    const float size = h * (h > 80 ? .36f : .37f), side = h * .44f, glyph = icon ? h * .46f : 0, gap = icon ? h * .18f : 0;
    const float words = c.width(Font::SemiBold, size, label), wide = std::max(w, side * 2 + glyph + gap + words);
    const SDL_FRect at{x, y, wide, h};
    // 4: off for a moment, as while a check runs. The player stays on it instead of being moved to the next thing.
    const bool waits = style == 4 && m_focus[focus_key(1)] == id, on = style < 3 ? item(id, at, std::move(run)) : waits ? item(id, at, {}) : false;
    if (style == 4) style = 3;
    const Colour ground = style == 1 ? (on ? kGold : kAmber) : style == 3 ? kControl.alpha(.6f) : on ? kControlHi : kControl;
    const Colour ink = style == 1 ? kBarInk : style == 2 ? kErr : style == 3 ? kDim : kText;
    c.round(x, y, wide, h, 10, ground);
    const float from = x + (wide - glyph - gap - words) / 2;
    if (icon) c.icon(icon, from, y + (h - glyph) / 2, glyph, ink, 24, 2);
    c.text(Font::SemiBold, size, from + glyph + gap, y + h / 2, label, ink);
    if (style != 3 || waits) focus_ring(id, at, 10);
    return wide;
}

void App::chip(float x, float y, const std::string& text, Colour ink, Align align) {
    const float w = c.width(Font::Medium, 20, text) + 28;
    if (align == Align::Right) x -= w;
    c.round(x, y - 18, w, 36, 6, kDeep);
    c.text(Font::Medium, 20, x + 14, y, text, ink);
}

float App::notice(float x, float y, float w, const std::string& text, bool bad, float room) {  // room: kept free at its right
    const auto lines = c.wrap(Font::Regular, 24, text, w - 116 - room);
    const float h = std::max(1.f, float(lines.size())) * 34 + 38;
    c.round(x, y, w, h, 12, kPanel.mix(bad ? kErr : kAmber, .09f));
    c.icon(bad ? kWarn : kInfo, x + 26, y + 36 - 16, 34, bad ? kErr : kAmber);
    for (std::size_t i = 0; i < lines.size(); i++) c.text(Font::Regular, 24, x + 82, y + 36 + float(i) * 34, lines[i], kBody);
    return h;
}

void App::head(float x, float& y, const std::string& title, const std::string& crumb) {
    if (!crumb.empty()) {
        c.icon(kArrow, x - 4, y - 14, 28, kDim);
        c.text(Font::Medium, 22, x + 30, y, crumb, kDim);
        y += 46;
    }
    c.text(Font::SemiBold, 42, x, y + 6, title, kText);
    y += 58;
}

void App::begin_scroll(float top, float bottom) {
    m_top = top;
    m_bottom = bottom;
    m_scroll += (m_scroll_to - m_scroll) * .22f;
    if (std::fabs(m_scroll - m_scroll_to) < .5f) m_scroll = m_scroll_to;
    const SDL_FRect box{0, top, Canvas::kWidth, bottom - top};
    c.clip(&box);
}

void App::keep_in_view(float height, float room) {
    if (m_dialog) return;
    if (m_zone == 0) { m_scroll_to = 0; return; }  // in the games' list: the page as it opens
    const std::string& id = m_focus[focus_key(1)];
    const Item* on = nullptr;
    for (const Item& i : m_items) if (i.zone == 1 && i.id == id) { on = &i; break; }
    if (!on) return;
    const auto place = [this](float at) { return at + m_scroll - m_top; };  // on the page, from its top
    const float top = place(on->at.y), foot = top + on->at.h;
    float from = 0, to = height;
    for (const Item& i : m_items) {
        if (i.zone != 1 || &i == on) continue;
        const float a = place(i.at.y), b = a + i.at.h;
        if (b <= top + 1) from = std::max(from, b);
        else if (a >= foot - 1) to = std::min(to, a);
    }
    // Under it only what is in its own panel, unless it is the last one: the next thing brings the rest.
    if (to < height) {
        to = foot + 40;
        for (const SDL_FRect& p : m_panels) if (place(p.y) <= top + 1 && place(p.y + p.h) >= foot - 1) to = std::max(to, place(p.y + p.h) + 20);
    }
    from = std::min(from, top - 40);
    to = std::max(to, foot + 40);
    if (to > m_scroll_to + room) m_scroll_to = to - room;
    if (from < m_scroll_to) m_scroll_to = from;
    // The thing itself comes first, its top before its foot.
    if (foot + 40 > m_scroll_to + room) m_scroll_to = foot + 40 - room;
    if (top - 40 < m_scroll_to) m_scroll_to = std::max(0.f, top - 40);
}

void App::end_scroll(float y) {
    c.clip(nullptr);
    const float height = y + m_scroll - m_top, room = m_bottom - m_top;
    keep_in_view(height, room);
    m_scroll_to = std::clamp(m_scroll_to, 0.f, std::max(0.f, height - room));
    if (height > room + 1) {
        const float bar = room * room / height;
        c.round(1898, m_top + 8 + m_scroll / height * (room - 16), 6, bar - 16, 3, Colour::hex(0xffffff, .2f));
        if (m_scroll < m_scroll_to || m_scroll < height - room - 2) c.gradient(kRailWidth, m_bottom - 40, Canvas::kWidth - kRailWidth, 40, kInk.alpha(0), kInk.alpha(.9f), true);
    }
    m_top = m_bottom = 0;
}

// ---- around the page

void App::header() {
    const Look l = look_of(here().game->id);
    c.glow(960, 0, 1200, 190, l.glow.alpha(.07f));
    if (!c.picture("logo", 56, 20, 64, 64)) c.round(56, 20, 64, 64, 14, kPanelHi);
    c.text(Font::Name, 38, 138, 53, "RAC-RS", kText);

    struct Tab { const char* name; const char* icon; Page page; };
    constexpr Tab tabs[2] = {{"Games", kLibrary, Page::Games}, {"Settings", kGear, Page::Settings}};
    float w[2], all = 0;
    for (int i = 0; i < 2; i++) all += w[i] = c.width(Font::SemiBold, 25, tabs[i].name) + 94;
    float x = 960 - (all + 8) / 2;
    const auto shoulder = [&](float at, const char* t) { c.round(at, 34, 54, 36, 9, kControl); c.text(Font::SemiBold, 21, at + 27, 52, t, kSoft, Align::Centre); };
    shoulder(x - 78, "L1");
    for (int i = 0; i < 2; i++) {
        const bool on = (i == 0) == (m_page == Page::Games);
        if (on) c.round_gradient(x, 24, w[i], 56, 10, kBarTop, kBarBottom);
        c.icon(tabs[i].icon, x + 24, 38, 28, on ? kBarInk : kSoft, 24, 2);
        c.text(Font::SemiBold, 25, x + 64, 52, tabs[i].name, on ? kBarInk : kBody);
        x += w[i] + 8;
    }
    shoulder(x + 16, "R1");
    if (m_update_known && !m_new.build.empty()) {
        const float cw = c.width(Font::SemiBold, 21, "Update available") + 72;
        c.round(kRight - cw, 30, cw, 44, 22, kAmber.alpha(.16f));
        c.icon(kDownload, kRight - cw + 16, 39, 26, kGold, 24, 2);
        c.text(Font::SemiBold, 21, kRight - 20, 52, "Update available", kGold, Align::Right);
    } else if (m_free) c.text(Font::Regular, 22, kRight, 52, size_text(m_free) + " free", kDim, Align::Right);
    c.rect(0, kHeader - 1, Canvas::kWidth, 1, kLine);
}

namespace {
constexpr const char* kCross = "M7.5 7.5l9 9M16.5 7.5l-9 9";
constexpr const char* kCircle = "M12 6.2a5.8 5.8 0 1 0 0 11.6 5.8 5.8 0 0 0 0-11.6z";
constexpr const char* kSquare = "M7 7h10v10H7z";
constexpr const char* kPad = "M9.5 3.5h5v6h6v5h-6v6h-5v-6h-6v-5h6z";
constexpr const char* kLines = "M7 9h10M7 12h10M7 15h10";
}  // namespace

void App::hints() {
    c.rect(0, kFoot, Canvas::kWidth, Canvas::kHeight - kFoot, kDeep);
    float x = 56;
    const float y = kFoot + 32;
    const auto hint = [&](const char* shape, Colour ink, const char* words) {
        if (shape == kPad) c.icon(shape, x, y - 18, 36, kSoft, 24, 1.8f);
        else if (shape == kLines) { c.round(x, y - 15, 44, 30, 15, kControlHi); c.icon(shape, x + 6, y - 16, 32, kText, 24, 1.8f); x += 8; }
        else { c.round(x, y - 18, 36, 36, 18, kControlHi); c.icon(shape, x + 2, y - 16, 32, ink, 24, 2.1f); }
        x += 48;
        x += c.text(Font::Medium, 22, x, y, words, kSoft) + 40;
    };
    const Item* i = focused();
    hint(kPad, kSoft, i && i->turn ? "Choose, change" : "Choose");
    const bool list = m_zone == 0 && !m_dialog;
    if (list) hint(kCross, Colour::hex(0x9db7ff), "Open");
    else if (i && i->ok) hint(kCross, Colour::hex(0x9db7ff), i->turn ? "Next" : "Select");
    if (i && i->square) hint(kSquare, Colour::hex(0xf3a6d8), "On or off");
    if (m_dialog || !list) hint(kCircle, Colour::hex(0xff9a8f), m_dialog ? "Close" : m_page == Page::Folders && !m_folder.empty() ? "Up" : "Back");
    if (!m_dialog && m_page == Page::Games) hint(kLines, kText, "More");
    // A job goes on whatever page is open.
    const JobView j = m_jobs.view();
    if (j.state == JobView::State::Running) {
        std::string t = j.title + ": " + (j.note.empty() ? j.phase : j.note);
        const float w = c.width(Font::Medium, 22, t);
        c.text(Font::Medium, 22, kRight, y, t, kAmber, Align::Right, 760);
        const float at = kRight - std::min(w, 760.f) - 30, a = float(std::fmod(m_now * 1.6, 1.0)) * 6.2832f;
        for (int k = 0; k < 8; k++) { const float b = a + float(k) * .785f; c.round(at + std::cos(b) * 10 - 2, y + std::sin(b) * 10 - 2, 5, 5, 2.5f, kAmber.alpha(.15f + .1f * float(k))); }
    }
}

App::DiscPose App::pose(std::size_t n, bool picked) {
    constexpr DiscPose rest{0, 1, 0, .85f}, under{10, 1.1f, 4, 1}, open{-8, 1.1f, 0, 1};
    if (m_discs.size() <= n) m_discs.resize(n + 1, {rest, rest, -10, -1});
    DiscMove& d = m_discs[n];
    // cubic-bezier(.34, 1.45, .64, 1) over half a second: a little past the mark, then back.
    const auto now = [&] {
        const float x = std::clamp(float((m_now - d.start) / .5), 0.f, 1.f);
        float t = x;
        for (int i = 0; i < 6; i++) {
            const float u = 1 - t, at = 3 * u * u * t * .34f + 3 * u * t * t * .64f + t * t * t, slope = 3 * u * u * .34f + 6 * u * t * .3f + 3 * t * t * .36f;
            t = std::clamp(t - (at - x) / std::max(slope, .05f), 0.f, 1.f);
        }
        const float u = 1 - t, k = x >= 1 ? 1 : 3 * u * u * t * 1.45f + 3 * u * t * t + t * t * t;
        const auto mix = [k](float a, float b) { return a + (b - a) * k; };
        return DiscPose{mix(d.from.turn, d.to.turn), mix(d.from.size, d.to.size), mix(d.from.right, d.to.right), std::clamp(mix(d.from.shown, d.to.shown), 0.f, 1.f)};
    };
    const int want = !picked ? 0 : zone() == 0 ? 1 : 2;
    if (want != d.want) {
        const DiscPose at = now();
        const bool first = d.want < 0;  // the list as it opens stands still
        d.to = want == 0 ? rest : want == 1 ? under : open;
        d.from = first ? d.to : at;
        d.start = m_now;
        d.want = want;
    }
    return now();
}

void App::rail() {
    c.rect(0, kHeader, kRailWidth, kFoot - kHeader, kRail);
    const float h = 146, top = kHeader + (kFoot - kHeader - h * float(m_states.size())) / 2;
    for (std::size_t n = 0; n < m_states.size(); n++) {
        const GameState& s = m_states[n];
        const float y = top + float(n) * h;
        const std::string id = "g" + std::to_string(n);
        const SDL_FRect at{20, y + 5, kRailWidth - 40, h - 10};
        const bool picked = int(n) == m_game;
        m_focus["list"] = "g" + std::to_string(m_game);
        item(id, at, [] {});
        if (picked) c.round(at.x, at.y, at.w, at.h, 12, kRail.mix(kAmber, .12f));
        const float side = 96, ix = at.x + 18, iy = y + (h - side) / 2;
        const bool later = s.kind != GameState::Kind::Play;
        // The game's own disc, where its picture is here; else its number.
        const DiscPose p = pose(n, picked);
        const float across = (side + 14) * p.size;
        const bool print = c.picture(s.game->id + "-" + s.print, ix + side / 2 - across / 2 + p.right, iy + side / 2 - across / 2, across, across, later ? std::min(.6f, p.shown) : p.shown, .5f, p.turn);
        if (!print) {
        c.round(ix, iy, side, side, 22, Colour::hex(0x1c1b1b));
        const SDL_FRect in{ix, iy, side, side};
        c.clip(&in);
        c.glow(ix + side / 2, iy, side * .7f, side * .55f, look_of(s.game->id).glow.alpha(.75f));
        c.clip(nullptr);
        c.corners(ix, iy, side, side, 22, picked ? kRail.mix(kAmber, .12f) : kRail);
        c.text(Font::Name, 46, ix + side / 2, iy + side / 2, std::to_string(n + 1), later ? kAmber.alpha(.55f) : kAmber, Align::Centre);
        }
        const float tx = ix + side + 22, room = at.x + at.w - tx - 12;
        const auto lines = c.wrap(Font::SemiBold, 25, short_title(s.game->title), room);
        const bool two = lines.size() > 1;
        for (std::size_t i = 0; i < lines.size() && i < 2; i++) c.text(Font::SemiBold, 25, tx, y + h / 2 + (two ? -32 : -17) + float(i) * 31, lines[i], picked ? kGold : kText, Align::Left, room);
        const Colour tone = s.tone == GameState::Tone::Ok ? kOk : s.tone == GameState::Tone::Warn ? kAmber : kDim;
        const float sy = y + h / 2 + (two ? 32 : 20);
        c.round(tx, sy - 5, 10, 10, 5, tone);
        c.text(Font::Regular, 21, tx + 20, sy, s.status, kSoft, Align::Left, room - 20);
        focus_ring(id, at, 12);
    }
}

float App::job_strip(float x, float y, float w, const JobView& j) {
    const Strings tail = m_details ? Strings(j.lines.end() - std::ptrdiff_t(std::min<std::size_t>(8, j.lines.size())), j.lines.end()) : Strings{};
    const float h = 148 + (m_details ? 8 * 29 + 24 : 0);
    panel(x, y, w, h);
    std::string phase = j.phase;
    if (j.steps > 1) phase += "  (" + std::to_string(j.step) + " of " + std::to_string(j.steps) + ")";
    c.text(Font::SemiBold, 26, x + 30, y + 38, phase, kText);
    c.text(Font::Medium, 24, x + w - 30, y + 38, j.note, kGold, Align::Right);
    const float bx = x + 30, bw = w - 60, by = y + 68;
    c.round(bx, by, bw, 12, 6, kDeep);
    if (j.percent >= 0) c.round(bx, by, std::max(12.f, bw * float(j.percent) / 100), 12, 6, kAmber);
    else {  // no count: a light that goes to and fro
        const float t = float(std::fmod(m_now / 2.2, 1.0)), s = .5f - .5f * std::cos(t * 6.2832f);
        c.round(bx + (bw - 260) * s, by, 260, 12, 6, kAmber.alpha(.85f));
    }
    const std::string time = elapsed_text(j.seconds) + (j.left.empty() ? "" : " \xc2\xb7 " + j.left);
    c.text(Font::Regular, 22, x + 30, y + 113, time, kSoft);
    const std::string last = j.lines.empty() ? "" : j.lines.back();
    const float from = c.width(Font::Regular, 22, time) + 60;
    if (!m_details) c.text(Font::Regular, 20, x + 30 + from, y + 113, last.substr(last.find_first_not_of(' ') == std::string::npos ? 0 : last.find_first_not_of(' ')), kDim, Align::Left, w - from - 260);
    const float dw = c.width(Font::Medium, 21, "Details") + 60;
    const SDL_FRect d{x + w - 30 - dw, y + 92, dw, 42};
    const SDL_FRect strip{x, y, w, h};  // the whole strip, so Down finds it from anywhere above
    const bool on = item("details", strip, [this] { m_details = !m_details; });
    c.round(d.x, d.y, d.w, d.h, 8, on ? kControlHi : kControl);
    c.text(Font::Medium, 21, d.x + 18, d.y + 21, "Details", kText);
    c.icon(m_details ? "M6 15l6-6 6 6" : "M6 9l6 6 6-6", d.x + d.w - 36, d.y + 10, 22, kSoft);
    focus_ring("details", strip, 12);
    if (m_details) {
        c.round(x + 30, y + 148, w - 60, 8 * 29 + 4, 8, kDeep);
        if (tail.empty()) c.text(Font::Regular, 19, x + 48, y + 172, "Nothing has been printed yet.", kDim);
        for (std::size_t i = 0; i < tail.size(); i++) c.text(Font::Regular, 19, x + 48, y + 166 + float(i) * 29, tail[i], kSoft, Align::Left, w - 96);
    }
    return h;
}

// ---- pages

void App::games_page() {
    GameState& s = here();
    const Look l = look_of(s.game->id);
    begin_scroll(kHeader, kFoot);
    float y = kHeader + 40 - m_scroll;

    if (!s.crash.empty() && s.kind == GameState::Kind::Play) {
        const float x = kRight - 26 - c.width(Font::SemiBold, 60 * .37f, "Dismiss") - 60 * .88f, top = y;
        const float h = notice(kLeft, y, kWide, "The game crashed last time. That is a problem in this port, not something you did, and your saves are kept. These files help to fix it: crash.txt, start.txt and stderr.txt in " + home(m_library.paths(), *s.game), true, kRight - x + 20);
        button("crash", x, top + (h - 60) / 2, "Dismiss", nullptr, [this] {
            std::string error;
            if (!m_library.set_value(crash_key(*here().game), here().crash, error)) toast(error, true);
            m_focus[focus_key(1)] = "main";
            refresh();
        }, 0);
        y += h + 28;
    }

    // The band: the game's name and what to do next.
    const float hero = 388;
    const SDL_FRect band{kLeft, std::max(y, kHeader), kWide, std::max(0.f, std::min(y + hero, kFoot) - std::max(y, kHeader))};
    c.round_gradient(kLeft, y, kWide, hero, 12, l.from.mix(l.to, .06f), l.to);
    if (band.h > 24) {
        c.clip(&band);
        if (c.picture(s.game->id, kLeft, y, kWide, hero)) {  // dark where the words are, and at the foot
            c.gradient(kLeft, y, kWide * .7f, hero, kInk.alpha(.86f), kInk.alpha(0), false);
            c.gradient(kLeft, y + hero * .4f, kWide, hero * .6f, kInk.alpha(0), kInk.alpha(.8f), true);
        } else c.glow(kLeft + kWide * .72f, y, kWide * .55f, hero * .8f, l.from.mix(Colour::hex(0xffffff), .12f).alpha(.5f));
        const SDL_FRect page{0, kHeader, Canvas::kWidth, kFoot - kHeader};
        c.clip(&page);
        c.corners(kLeft, y, kWide, hero, 12, kInk);
    }
    const std::size_t cut = s.game->title.find(": ");
    const std::string series = s.game->title.substr(0, cut), name = cut == std::string::npos ? "" : s.game->title.substr(cut + 2);
    c.text(Font::SemiBold, 23, kLeft + 42, y + 48, std::to_string(s.game->year) + (s.image ? "   \xc2\xb7   " + s.image->disc->region : ""), kAmber);
    c.text(Font::Name, 56, kLeft + 40, y + 106, series, kText);
    if (!name.empty()) c.text(Font::Name, 56, kLeft + 40, y + 174, name, kText);

    const float bx = kLeft + 40, by = y + hero - 40 - 96;
    float after = bx + button("main", bx, by, s.label, s.icon, [this] { main_action(); }, s.disabled ? 3 : s.primary ? 1 : 0, 96, 330) + 18;
    const SDL_FRect m{after, by, 96, 96};
    const bool on = item("more", m, [this] { more(); });
    c.round(m.x, m.y, m.w, m.h, 10, on ? kControlHi : kDeep.alpha(.75f));
    c.icon(kMore, m.x + 26, m.y + 26, 44, kText, 24, 2);
    focus_ring("more", m, 10);
    after += 96 + 34;
    if (!s.hint.empty()) {
        const auto lines = c.wrap(Font::Regular, 23, s.hint, kRight - 40 - after);
        const float step = 31, from = by + 48 - float(lines.size() - 1) * step / 2;
        for (std::size_t i = 0; i < lines.size(); i++) c.text(Font::Regular, 23, after, from + float(i) * step, lines[i], kText);
    }
    y += hero + 28;

    const auto words = [&](const char* icon, const std::string& title, const std::string& text) {
        const auto lines = c.wrap(Font::Regular, 24, text, kWide - 60);
        const float h = 88 + float(lines.size()) * 34 + 12;
        panel(kLeft, y, kWide, h);
        c.icon(icon, kLeft + 30, y + 26, 34, kAmber);
        c.text(Font::SemiBold, 27, kLeft + 80, y + 43, title, kText);
        for (std::size_t i = 0; i < lines.size(); i++) c.text(Font::Regular, 24, kLeft + 30, y + 98 + float(i) * 34, lines[i], kBody);
        y += h + 28;
    };
    if (s.kind == GameState::Kind::Later)
        words(kInfo, "Not playable yet", short_title(s.game->title) + " is not part of RAC-RS for PS5 yet. It comes with an update, and will then be installed and removed by itself, like every game here." + (s.image ? " Your disc image of it is already here." : ""));
    else if (s.kind == GameState::Kind::Play)
        words(kDisc, "Runs from your disc image", s.image->path + ". The PS5 builds the game's code from it as the game starts, so nothing has to be prepared.");
    else
        words(kFolder, "Your disc", "Copy the image (.iso) of your own disc to " + m_library.paths().images() + " on the PS5. A disc image that OpenRAC already has is found too, and Settings has a button to choose any other folder. This game plays from the United States disc" + (s.game->discs.empty() ? "" : " (" + s.game->discs[0].serial.substr(0, 4) + "-" + s.game->discs[0].serial.substr(5, 3) + s.game->discs[0].serial.substr(9) + ")") + ".");
    end_scroll(y + 12);
}

void App::settings_page() {
    const float x = 260, w = 1400;
    begin_scroll(kHeader, kFoot);
    float y = kHeader + 52 - m_scroll;
    head(x, y, "Settings", "");
    const JobView j = m_jobs.view();
    if (j.kind == "update" && j.state == JobView::State::Failed) y += notice(x, y, w, "The update did not finish. " + j.error, true) + 28;
    if (j.state == JobView::State::Running) {
        y += job_strip(x, y, w, j) + 16;
        if (!j.final) { button("stop", x, y, "Stop", nullptr, [this] { m_jobs.stop(); }, 0, 58); y += 58 + 28; }
        else y += 12;
    } else {
        const bool any = !m_new.build.empty();
        const float h = 240;
        panel(x, y, w, h, any);
        c.icon(kRefresh, x + 30, y + 24, 34, kAmber);
        c.text(Font::SemiBold, 27, x + 80, y + 41, "Updates", kText);
        c.text(Font::Regular, 22, x + w - 30, y + 41, m_here.build.empty() ? "" : "Build " + m_here.build + " \xc2\xb7 RAC-RS " + m_here.racrs + day(m_here.date), kSoft, Align::Right);
        const std::string said = m_replaced ? "The update is in place. Close RAC-RS and open it again." : m_checking ? "Checking\xe2\x80\xa6" : any ? "Build " + m_new.build + " is available" + day(m_new.date) + "."
            : !m_update_error.empty() ? "The last check did not work: " + m_update_error : !m_update_known ? "Not checked yet." : m_checked.build.empty() ? "Nothing is published on this channel yet." : "This is the newest version.";
        c.text(Font::Regular, 23, x + 30, y + 92, said, any ? kGold : kBody, Align::Left, w - 60);
        c.text(Font::Regular, 21, x + 30, y + 128, m_channel == "latest" ? "Latest: every new build. It may have new problems." : m_channel == "off" ? "Off: nothing is checked until you ask." : "Stable: only builds that were played and found good.", kDim);
        float bx = x + 30;
        if (any && !m_replaced) bx += button("update", bx, y + h - 82, "Update to build " + m_new.build, kDownload, [this] { get_update(); }, 1, 58) + 16;
        bx += button("check", bx, y + h - 82, "Check now", kRefresh, [this] { look_for_update(true); }, m_replaced ? 3 : m_checking ? 4 : 0, 58) + 16;
        button("channel", bx, y + h - 82, std::string("Get: ") + (m_channel == "latest" ? "Latest" : m_channel == "off" ? "Off" : "Stable"), kGear, [this] {
            std::string error;
            const std::string to = m_channel == "stable" ? "off" : m_channel == "latest" ? "stable" : "latest";
            if (!update::set_channel(m_library.paths(), to, error)) { toast(error, true); return; }
            m_channel = to;
            m_new = {};
            m_checked = {};
            m_update_known = false;
            m_update_error.clear();
            if (to != "off") look_for_update(false);
        }, m_checking ? 4 : 0, 58);
        y += h + 28;
    }
    {
        const float h = 200;
        const bool on = m_library.value("meter", "on") != "off";
        panel(x, y, w, h);
        c.icon(kPlay, x + 30, y + 24, 34, kAmber);
        c.text(Font::SemiBold, 27, x + 80, y + 41, "Frame rate on the screen", kText);
        c.text(Font::Regular, 23, x + 30, y + 88, "Shows the frame rate in a corner while you play. Everything else about a game is set in the game's own menu.", kBody, Align::Left, w - 60);
        button("meter", x + 30, y + h - 82, on ? "On" : "Off", kGear, [this, on] { std::string error; if (!m_library.set_value("meter", on ? "off" : "on", error)) toast(error, true); }, 0, 58);
        y += h + 28;
    }
    {
        const float h = 200;
        if (m_now - m_art_looked > 1) { m_art_looked = m_now; m_art_all = art::complete(m_library.paths()); }
        const bool all = m_art_all;
        panel(x, y, w, h);
        c.icon(kDownload, x + 30, y + 24, 34, kAmber);
        c.text(Font::SemiBold, 27, x + 80, y + 41, "Artwork", kText);
        c.text(Font::Regular, 22, x + w - 30, y + 41, all ? "All there" : m_art_busy ? "Getting it\xe2\x80\xa6" : "Not all there", all ? kOk : kSoft, Align::Right);
        c.text(Font::Regular, 23, x + 30, y + 88, "The games\xe2\x80\x99 pictures come from SteamGridDB and the LaunchBox Games Database. They are Sony\xe2\x80\x99s and the studios\xe2\x80\x99.", kBody, Align::Left, w - 60);
        float bx = x + 30;
        bx += button("art", bx, y + h - 82, std::string("Get it by itself: ") + (m_art_wanted ? "On" : "Off"), kGear, [this] {
            std::string error;
            if (!art::set_wanted(m_library.paths(), !m_art_wanted, error)) { toast(error, true); return; }
            m_art_wanted = !m_art_wanted;
            if (m_art_wanted) get_art(); else m_art_stop = true;
        }, 0, 58) + 16;
        if (!all) button("art-now", bx, y + h - 82, "Try again", kRefresh, [this] { get_art(); }, m_art_busy ? 4 : 0, 58);
        y += h + 28;
    }
    {
        const float line = 56, h = 172 + std::max(1.f, float(m_found.size())) * line + 86;
        panel(x, y, w, h);
        c.icon(kFolder, x + 30, y + 24, 34, kAmber);
        c.text(Font::SemiBold, 27, x + 80, y + 41, "Disc images", kText);
        c.text(Font::Regular, 23, x + 30, y + 90, "Copy the images (.iso) of your own discs to this folder on the PS5. Those in OpenRAC's folder are used from there.", kBody);
        const std::string chosen = m_library.value("folder");
        c.text(Font::Medium, 24, x + 30, y + 130, m_library.paths().images() + (chosen.empty() ? "" : "   and   " + chosen), kGold, Align::Left, w - 60);
        float ly = y + 172;
        if (m_found.empty()) c.text(Font::Regular, 23, x + 30, ly + 22, m_looked_once ? "No images there yet." : "Looking\xe2\x80\xa6", kDim);
        for (const Image& i : m_found) {
            std::string said = i.why;
            if (i.disc) for (const Game& g : m_library.games()) if (g.id == i.game) said = short_title(g.title) + ", " + i.disc->region + (i.why.empty() ? i.good() ? "" : ": not playable yet" : ": " + i.why);
            if (!said.empty()) said[0] = char(std::toupper(static_cast<unsigned char>(said[0])));
            c.rect(x + 30, ly - 4, w - 60, 1, kLine);
            c.text(Font::Medium, 22, x + 30, ly + 24, i.name, kText, Align::Left, 480);
            c.text(Font::Regular, 21, x + 530, ly + 24, size_text(i.size), kSoft);
            c.text(Font::Medium, 21, x + w - 30, ly + 24, said, i.good() ? kOk : i.why.empty() ? kSoft : kErr, Align::Right, 600);
            ly += line;
        }
        float bx = x + 30;
        bx += button("look", bx, y + h - 82, "Look again", kRefresh, [this] { look(); }, m_looking ? 4 : 0, 58) + 16;
        bx += button("folder", bx, y + h - 82, chosen.empty() ? "Choose a folder" : "Change the folder", kFolder, [this, chosen] { open_folder(files::is_dir(chosen) ? chosen : ""); go(Page::Folders); }, 0, 58) + 16;
        if (!chosen.empty()) button("nofolder", bx, y + h - 82, "Stop using it", nullptr, [this] { std::string error; if (!m_library.set_value("folder", "", error)) toast(error, true); else look(); }, 0, 58);
        y += h + 28;
    }
    {
        const SDL_FRect at{x, y, w, 178};
        const bool lit = item("licences", at, [this] { go(Page::Licences); });
        panel(at.x, at.y, at.w, at.h, lit);
        c.icon(kBook, x + 30, y + 24, 34, kAmber);
        c.text(Font::SemiBold, 27, x + 80, y + 41, "About", kText);
        c.paragraph(Font::Regular, 23, x + 30, y + 92, "RAC-RS for PS5: a personal, unofficial build of RAC-RS. Not affiliated with or supported by RAC-RS's authors, Sony Interactive Entertainment or Insomniac Games. Open source, GPL-3.0-or-later: credits and licences.", kBody, w - 130, 34);
        c.icon(kNext, x + w - 62, y + 74, 32, kSoft);
        focus_ring("licences", at, 12);
        y += 178 + 28;
    }
    end_scroll(y + 12);
}

// ---- choosing a folder

void App::open_folder(const std::string& path) {
    m_folder = path;
    m_inside.clear();
    m_inside_images = 0;
    if (path.empty()) {
        std::vector<std::string> drives{"/data", "/mnt/ext0", "/mnt/ext1"};
        for (int i = 0; i < 8; i++) drives.push_back("/mnt/usb" + std::to_string(i));
        for (const std::string& d : drives) if (!files::list(d).empty()) m_inside.push_back(d);
    } else for (const std::string& n : files::list(path)) {
        if (n[0] == '.') continue;
        if (files::is_dir(path + "/" + n)) m_inside.push_back(path + "/" + n); else m_inside_images += is_iso(n);
    }
    m_scroll = m_scroll_to = 0;
    m_before.clear();
    m_focus[focus_key(1)] = m_folder.empty() ? "f0" : "use";
}

void App::up() {
    if (m_folder.empty()) { go(Page::Settings); return; }
    const std::string from = m_folder, over = from.substr(0, from.rfind('/'));
    open_folder(over.empty() || over == "/mnt" ? "" : over);
    for (std::size_t i = 0; i < m_inside.size(); i++) if (m_inside[i] == from) m_focus["p" + std::to_string(int(Page::Folders))] = "f" + std::to_string(i);
}

void App::folders_page() {
    const float x = 260, w = 1400;
    begin_scroll(kHeader, kFoot);
    float y = kHeader + 52 - m_scroll;
    head(x, y, m_folder.empty() ? "Choose a folder" : m_folder, "Settings");
    if (m_folder.empty()) { c.text(Font::Regular, 24, x, y + 8, "Open the drive and the folder your disc images (.iso) are in.", kBody); y += 50; }
    else {
        const std::string there = m_inside_images ? std::to_string(m_inside_images) + (m_inside_images == 1 ? " disc image" : " disc images") + " in this folder" : "No disc images right in this folder";
        const float bw = button("use", x, y, "Use this folder", kCheck, [this] {
            std::string error;
            if (!m_library.set_value("folder", m_folder, error)) { toast(error, true); return; }
            toast("Looking in " + m_folder);
            look();
            go(Page::Settings);
        }, m_inside_images ? 1 : 0, 66);
        c.text(Font::Medium, 24, x + bw + 28, y + 33, there, m_inside_images ? kOk : kDim);
        y += 66 + 26;
    }
    if (m_inside.empty()) c.text(Font::Regular, 24, x, y + 20, m_folder.empty() ? "No drive can be read." : "No folders in here.", kDim);
    for (std::size_t i = 0; i < m_inside.size(); i++) {
        const std::string id = "f" + std::to_string(i);
        const SDL_FRect at{x, y, w, 62};
        const bool lit = item(id, at, [this, i] { open_folder(std::string(m_inside[i])); });
        if (y < kFoot && y + 62 > kHeader) {
            c.round(at.x, at.y, at.w, at.h, 10, lit ? kPanelHi : kPanel);
            c.icon(kFolder, x + 24, y + 15, 32, kAmber);
            c.text(Font::Medium, 25, x + 76, y + 31, m_folder.empty() ? m_inside[i] : m_inside[i].substr(m_folder.size() + 1), kText, Align::Left, w - 150);
            c.icon(kNext, x + w - 52, y + 17, 28, kSoft);
            focus_ring(id, at, 10);
        }
        y += 72;
    }
    end_scroll(y + 12);
}

void App::licences_page() {
    const float x = 260, w = 1400;
    begin_scroll(kHeader, kFoot);
    float y = kHeader + 52 - m_scroll;
    head(x, y, "Credits and licences", "Settings");
    static const std::pair<const char*, const char*> all[] = {
        {"RAC-RS", "Its authors, github.com/AsobiCodes/rac-rs. The game itself, its name and its icon. GPL-3.0-or-later."},
        {"The PS5 port", "github.com/Squiggy0007/rac-rs-ps5, GPL-3.0-or-later: a personal build, not RAC-RS's own. Please send problems with it there, not to RAC-RS. Built on PS5_Vulkan, PS5_Mesa and PS5_PayloadSDK by Mihawk-99, ps5-payload-dev's SDK, Mesa's RADV and RUFFLE5."},
        {"This launcher", "From the OpenRAC PS5 port; its look follows OpenRAC's launcher, by the OpenRAC contributors. GPL-3.0-or-later."},
        {"AMD FidelityFX", "FSR 3.1, Advanced Micro Devices. MIT licence."},
        {"SDL, Mbed TLS, stb", "Sam Lantinga and the SDL contributors (Zlib licence); the Mbed TLS contributors (Apache 2.0); Sean Barrett (MIT or public domain)."},
        {"Inter, Audiowide", "The Inter Project Authors; Astigmatic. SIL Open Font License 1.1."},
        {"The games", "Ratchet & Clank is a trademark of Sony Interactive Entertainment. The games were made by Insomniac Games. No game is included or downloaded: everything comes from your own disc."},
    };
    int n = 0;
    for (const auto& [name, text] : all) {
        const auto lines = c.wrap(Font::Regular, 22, text, w - 60);
        const float h = 76 + float(lines.size()) * 32;
        const std::string id = "l" + std::to_string(n++);
        const SDL_FRect at{x, y, w, h};
        const bool lit = item(id, at, {});
        panel(at.x, at.y, at.w, at.h, lit);
        c.text(Font::SemiBold, 26, x + 30, y + 38, name, kText);
        for (std::size_t i = 0; i < lines.size(); i++) c.text(Font::Regular, 22, x + 30, y + 80 + float(i) * 32, lines[i], kBody);
        focus_ring(id, at, 12);
        y += h + 14;
    }
    end_scroll(y + 12);
}

void App::dialog() {
    const float in = std::min(1.f, float((m_now - m_opened) / .14));
    c.rect(0, 0, Canvas::kWidth, Canvas::kHeight, Colour::hex(0, .62f * in));
    const Dialog& d = *m_dialog;
    const float w = d.list ? 720 : 940, x = 960 - w / 2;
    std::vector<std::string> lines;
    for (std::size_t from = 0; from <= d.text.size();) {  // blank lines stay
        const std::size_t to = std::min(d.text.find('\n', from), d.text.size());
        const auto part = c.wrap(Font::Regular, 24, d.text.substr(from, to - from), w - 96);
        if (part.empty()) lines.emplace_back();
        lines.insert(lines.end(), part.begin(), part.end());
        from = to + 1;
    }
    float text = 0;
    for (const std::string& l : lines) text += l.empty() ? 18 : 34;
    const float buttons = d.list ? float(d.buttons.size()) * 74 : 72;
    const float h = 104 + text + 30 + buttons + 36, y = 540 - h / 2 + (1 - in) * 14;
    c.round(x, y, w, h, 16, kPanelHi);
    c.text(Font::SemiBold, 32, x + 48, y + 56, d.title, kText, Align::Left, w - 96);
    float ty = y + 112;
    for (const std::string& l : lines) { if (!l.empty()) c.text(Font::Regular, 24, x + 48, ty, l, !l.empty() && l[0] == '/' ? kGold : kBody); ty += l.empty() ? 18 : 34; }
    float bx = x + 48, by = y + 104 + text + 30;
    // The list may change while one of its buttons runs: each takes what it does with it.
    for (std::size_t i = 0; i < d.buttons.size(); i++) {
        const Button& b = d.buttons[i];
        const auto run = [this, act = b.run] { m_dialog.reset(); if (act) act(); };
        const float bw = button("=" + std::to_string(i), bx, by, b.label, nullptr, run, b.danger ? 2 : b.primary && !d.list ? 1 : 0, 62, d.list ? w - 96 : 180);
        if (d.list) by += 74; else bx += bw + 18;
    }
}

void App::draw(double now) {
    for (int i = 0; i < 4; i++) {
        c.take_sent();
        paint(now);
        if (!c.take_sent()) break;
    }
    c.present();
}

void App::paint(double now) {
    m_now = now;
    if (m_checking == 2) {
        m_checker.join();
        m_checking = 0;
        m_update_error = m_checked_error;
        m_new = {};
        m_update_known = m_update_error.empty();
        if (update::compare(m_checked.build, m_here.build) > 0) {
            m_new = m_checked;
            toast("Build " + m_new.build + " is available. Get it in Settings.");
        } else if (m_update_asked) toast(m_update_known ? "This is the newest version." : "The check did not work: " + m_update_error, !m_update_known);
    }
    if (m_art_came != m_art_seen) { m_art_seen = m_art_came; c.look_again(); }
    if (m_jobs.ended() != m_seen_jobs) { m_seen_jobs = m_jobs.ended(); ended(); }
    if (now - m_looked > 6) look();
    if (m_looking == 2) { m_finder.join(); m_looking = 0; m_found = std::move(m_seen); refresh(); }

    m_items.clear();
    m_panels.clear();
    c.begin(kInk);
    switch (m_page) {
        case Page::Games: games_page(); break;
        case Page::Settings: settings_page(); break;
        case Page::Licences: licences_page(); break;
        case Page::Folders: folders_page(); break;
    }
    if (m_page == Page::Games) rail();
    header();
    if (m_toast_until > now) {
        const float w = std::min(1300.f, c.width(Font::Medium, 24, m_toast) + 70), y = kFoot - 86;
        c.round(960 - w / 2, y, w, 62, 12, m_toast_bad ? kPanelHi.mix(kErr, .22f) : kPanelHi.mix(kAmber, .18f));
        c.text(Font::Medium, 24, 960, y + 31, m_toast, kText, Align::Centre, w - 60);
    }
    if (m_dialog) dialog();
    hints();
    m_before.swap(m_items);
    // What the player was on may be gone.
    if (!focused()) {
        std::string first;
        for (const Item& i : m_before) if (i.zone == zone()) { first = i.id; break; }
        if (!first.empty()) focus() = first;
        else if (!m_dialog && m_zone == 1 && (m_page == Page::Games)) m_zone = 0;
    }
}

