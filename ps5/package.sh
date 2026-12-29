#!/bin/bash
# Makes the app folder, its zip and what the channel "latest" says of it. SPDX-License-Identifier: GPL-3.0-or-later
#   package.sh OUT_DIR LAUNCHER_PROGRAM GAME_PROGRAM...
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; R="$(dirname "$HERE")"; OUT="$1"; L="$2"; shift 2; V="$(cat "$R/VERSION")"; . "$R/pins.sh"; WORK="${WORK:-$R/work}"
ID="$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["titleId"])' "$HERE/sce_sys/param.json")"
APP="$OUT/$ID"; rm -rf "$APP"; mkdir -p "$APP/sce_sys" "$APP/sce_module" "$APP/launcher"
cp "$L" "$APP/eboot.bin"; cp "$L.ps5/libc.prx" "$APP/sce_module/"; cp "$HERE/sce_sys/"{param.json,icon0.png} "$APP/sce_sys/"
sed -i "s/\"contentVersion\": \"[^\"]*\"/\"contentVersion\": \"$(printf '01.%03d.000' "$V")\"/" "$APP/sce_sys/param.json"; grep -q "01.$(printf %03d "$V").000" "$APP/sce_sys/param.json"
for g in "$@"; do cp "$g" "$APP/"; done
cp -r "$R/launcher/assets/." "$R/launcher/games.json" "$APP/launcher/"; cp "$R/LICENSE" "$R/NOTICE.md" "$WORK/rac-rs/oracle/stubs.txt" "$APP/"
if find "$APP" \( -iname '*.iso' -o -iname '*.elf' -o -iname '*.wad' -o -iname 'SC[UE]S*' \) | grep .; then echo "game data in the app" >&2; exit 1; fi
python3 - "$APP" "$V" "$RACRS_VERSION" "$R/NOTES" <<'PY'
import json, os, sys, time
app, build, version, notes = sys.argv[1:]
info = {"format": 1, "build": build, "racrs": version, "date": time.strftime("%Y-%m-%d", time.gmtime()), "notes": [l[2:].strip() for l in open(notes) if l.startswith("- ")]}
json.dump(info, open(app + "/launcher/build.json", "w"), indent=1)
files = sorted(os.path.relpath(os.path.join(d, f), app) for d, _, fs in os.walk(app) for f in fs)
json.dump(files + ["launcher/files.json"], open(app + "/launcher/files.json", "w"), indent=0)
PY
Z="$OUT/RAC-RS-PS5-build$V.zip"; rm -f "$Z"; (cd "$OUT" && zip -qrX "$(basename "$Z")" "$ID"); ls -la "$Z"; du -sh "$APP"
python3 - "$APP/launcher/build.json" "$Z" "$OUT/update.json" <<'PY'
import hashlib, json, os, sys
info = json.load(open(sys.argv[1])); z = sys.argv[2]
info |= {"source": os.environ.get("GITHUB_SHA", ""), "url": f"https://github.com/Squiggy0007/rac-rs-ps5/releases/download/latest/{os.path.basename(z)}", "size": os.path.getsize(z), "sha256": hashlib.sha256(open(z, "rb").read()).hexdigest()}
json.dump(info, open(sys.argv[3], "w"), indent=1)
PY
