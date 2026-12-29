// The games' pictures, fetched by each player's own launcher from where OpenRAC's came from. The app holds none of them:
// they are Sony Interactive Entertainment's and the studios'. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <string>

#include "library.h"

namespace art {
std::string folder(const Paths& paths);  // where the fetched ones are kept, and the player's own may be put
bool wanted(const Paths& paths);         // launcher.ini "artwork": on unless it says off
bool set_wanted(const Paths& paths, bool on, std::string& error);
bool complete(const Paths& paths);
// Fetches what is not there yet, one after the other; `came` after each. How many are still missing.
int fetch(const Paths& paths, const std::function<bool()>& go_on, const std::function<void()>& came, std::string& error);
// For the test: OpenRAC's own finish of a background and of a disc's scan.
bool finish(const std::string& name, const std::string& file, const std::string& to, std::string& error);
}  // namespace art
