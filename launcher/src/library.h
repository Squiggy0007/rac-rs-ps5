// The games there are, the player's discs and what can be done with each. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "json.h"

using Strings = std::vector<std::string>;

struct Disc {
    std::string serial, region, print;  // SCUS_971.99, United States, ntsc (which picture of the disc)
    std::uint64_t size = 0;             // 0: any
    bool plays = false;
};
// One entry of games.json. A game that has no program yet is shown as coming later. Every game is a program of its own
// (/app0/<program>), so that one can be added or left out without touching the others.
struct Game {
    std::string id, title, program;
    int year = 0;
    std::vector<Disc> discs;
};

struct Image {
    std::string path, name, serial, game, why;  // why: what is wrong with it, if anything
    const Disc* disc = nullptr;
    std::uint64_t size = 0;
    bool own = false;   // in this app's folder, not in OpenRAC's
    bool good() const { return disc && disc->plays && why.empty(); }
};

struct Paths {
    std::string data, app;
    std::string images() const { return data + "/iso"; }
    std::string ini() const { return data + "/launcher/launcher.ini"; }
};

namespace files {
bool exists(const std::string& path);
bool is_dir(const std::string& path);
std::optional<std::string> read(const std::string& path);
bool write_whole(const std::string& path, const std::string& text, std::string& error);  // beside, then renamed
Strings list(const std::string& dir);                                                     // names, sorted
bool make_dirs(const std::string& path);
// Links are taken away, never followed. go_on: asked before each file; false ends it.
bool remove_tree(const std::string& path, std::string& error, const std::function<bool()>& go_on = {});
}  // namespace files

class Library {
public:
    explicit Library(Paths paths) : m_paths(std::move(paths)) {}
    bool load(std::string& error);
    const Paths& paths() const { return m_paths; }
    const std::vector<Game>& games() const { return m_games; }
    bool has_program(const Game& g) const { return !g.program.empty() && files::exists(m_paths.app + "/" + g.program); }
    // Every disc image in the places looked in, each told by the name of the program on it.
    std::vector<Image> images() const;
    // A setting of the launcher's own file.
    std::string value(const std::string& key, const std::string& otherwise = "") const;
    bool set_value(const std::string& key, const std::string& to, std::string& error) const;

private:
    Paths m_paths;
    std::vector<Game> m_games;
};

bool is_iso(const std::string& name);
std::string size_text(std::uint64_t bytes);
std::string elapsed_text(double seconds);

namespace ini {
std::optional<std::string> read_value(const std::string& text, const std::string& key);
std::string with_value(const std::string& text, const std::string& key, const std::string& value);
}  // namespace ini
