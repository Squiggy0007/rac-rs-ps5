// The launcher's parts without its window, for tests/run.py. SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include <cstring>

#include "host.h"
#include "install.h"
#include "update.h"

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    const Paths paths{host_data_root(), host_app_root()};
    if (what == "install" && argc == 3) return install::run(argv[2], paths.app, install::title_of(paths), host_app_places(), [](const std::string& l) { std::puts(l.c_str()); }, [] { return true; });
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
