// The launcher's parts without its window, for tests/run.py. SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstring>

#include "host.h"
#include "install.h"
#include "packs.h"
#include "update.h"

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    const Paths paths{host_data_root(), host_app_root()};
    if (what == "install" && argc == 3) return install::run(argv[2], paths.app, install::title_of(paths), host_app_places(), [](const std::string& l) { std::puts(l.c_str()); }, [] { return true; });
    const auto say = [](const std::string& l) { std::puts(l.c_str()); };
    std::string why;
    if (what == "pack" && argc == 4) return packs::install(paths, argv[2], argv[3], say, [] { return true; });
    if (what == "pack-off" && argc == 4) return !packs::set_on(paths, argv[2], argv[3], false, why);
    if (what == "pack-on" && argc == 4) return !packs::set_on(paths, argv[2], argv[3], true, why);
    if (what == "pack-remove" && argc == 4) return !packs::remove(paths, argv[2], argv[3], why);
    if (what == "packs") {
        Library l(paths);
        if (!l.load(why)) return 1;
        for (const packs::Archive& a : packs::archives(l)) std::printf("archive|%s|%s\n", a.name.c_str(), a.game.c_str());
        for (const Game& g : l.games()) for (const packs::Pack& k : packs::installed(paths, g.id)) std::printf("pack|%s|%s|%s|%d\n", g.id.c_str(), k.id.c_str(), k.name.c_str(), k.on);
        return 0;
    }
    if (what == "images") {
        Library l(paths);
        std::string error;
        if (!l.load(error)) { std::puts(error.c_str()); return 1; }
        for (const Image& i : l.images()) std::printf("%s|%s|%s|%s|%d\n", i.name.c_str(), i.serial.c_str(), i.game.c_str(), i.why.c_str(), i.good());
        return 0;
    }
    std::puts("install ZIP | images");
    return 2;
}
