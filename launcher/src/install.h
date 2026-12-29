// Puts a downloaded version of the app in the place of this one. SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <string>

#include "library.h"

namespace install {
constexpr const char* kSpare = ".update";  // in the app's folder: the new files before the change-over, the old ones after it
// What is the same stays. The rest is written beside, checked, then changed over by renaming: a run that stops before that
// changes nothing, and one that fails in the middle takes everything back. `places`: where apps are kept, a line each.
int run(const std::string& zip, const std::string& app, const std::string& title, const std::string& places,
        const std::function<void(const std::string&)>& line, const std::function<bool()>& go_on);
std::string title_of(const Paths& paths);  // PPSA94792
}  // namespace install
