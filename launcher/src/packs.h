// Texture packs made for PCSX2: found as .7z or .zip, unpacked into a game's mods folder, switched on and off.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "library.h"

namespace packs {
struct Archive { std::string path, name, game; std::uint64_t size = 0; };  // game: told by the serial in its name; "" unknown
struct Pack { std::string id, name; bool on = false; };

std::string folder(const Paths& paths);                             // where the player puts them
std::string mods(const Paths& paths, const std::string& game);      // where the game looks
std::vector<Archive> archives(const Library& library);
std::vector<Pack> installed(const Paths& paths, const std::string& game);
bool set_on(const Paths& paths, const std::string& game, const std::string& id, bool on, std::string& error);
bool remove(const Paths& paths, const std::string& game, const std::string& id, std::string& error);
// Unpacked beside, then put in place and switched on. Only pictures are taken.
int install(const Paths& paths, const std::string& game, const std::string& archive,
            const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on);
}  // namespace packs
