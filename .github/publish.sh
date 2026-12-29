#!/bin/bash
# publish.sh build    dist/ joins the release "latest", the channel of every build
# publish.sh stable   build $V becomes a release of its own, v0.$V, and what "stable" points to          SPDX-License-Identifier: GPL-3.0-or-later
# Stores list the newest release of a repository, test builds too, so only the played builds get one (ProsperoStore's docs/automation.md).
set -euo pipefail
page() { gh release view "$1" > /dev/null 2>&1 || gh release create "$1" --prerelease --title "Channel: $1" --notes "-"; }
case "$1" in
build)
  page latest
  if gh release view latest --json assets -q '.assets[].name' | grep -qx "update-$V.json"; then echo "build $V is published already: a new one needs a new number in VERSION"; exit 0; fi
  newest=$(gh release view latest --json assets -q '.assets[].name' | sed -n 's/^update-\(.*\)\.json$/\1/p' | sort -V | tail -1)
  if [[ -n "$newest" && "$(printf '%s\n' "$newest" "$V" | sort -V | tail -1)" != "$V" ]]; then echo "build $newest is newer than $V and published already"; exit 0; fi
  gh release upload latest dist/*.zip --clobber
  cp dist/update.json "update-$V.json"; gh release upload latest "update-$V.json" --clobber
  gh release upload latest dist/update.json --clobber        # last: from here on launchers see it
  { echo "Every build, for testing. This one: build $V, RAC-RS $C."; echo; sed -n 's/^- /- /p' NOTES; } > notes.md
  gh release edit latest --prerelease --title "Build $V" --notes-file notes.md
  # the last five builds stay
  gh release view latest --json assets -q '.assets[].name' | sed -n 's/^update-\(.*\)\.json$/\1/p' | sort -V | head -n -5 | while read -r old; do
    gh release delete-asset latest "update-$old.json" -y || true; gh release delete-asset latest "RAC-RS-PS5-build$old.zip" -y || true; done ;;
stable)
  [[ "$V" =~ ^[0-9]+$ ]] || { echo "a build number, such as 16"; exit 1; }
  mkdir -p now; gh release download latest -p "update-$V.json" -p "RAC-RS-PS5-build$V.zip" -D now
  mv "now/RAC-RS-PS5-build$V.zip" now/RAC-RS-PS5.zip; mv "now/update-$V.json" now/update.json
  python3 - now/update.json "$V" > now/source <<'PY'
import hashlib, json, sys
path, v = sys.argv[1:]
i = json.load(open(path))
if hashlib.sha256(open("now/RAC-RS-PS5.zip", "rb").read()).hexdigest() != i["sha256"]: sys.exit("the build is not the one its update.json describes")
i["url"] = f"https://github.com/Squiggy0007/rac-rs-ps5/releases/download/v0.{v}/RAC-RS-PS5.zip"
json.dump(i, open(path, "w"), indent=1)
open("notes.md", "w").write("".join(f"- {n}\n" for n in i["notes"]) + f"\nRAC-RS {i['racrs']}. No game is included: every game is set up on the PS5 from your own disc.\n")
print(i.get("source", ""))
PY
  gh release view "v0.$V" > /dev/null 2>&1 || gh release create "v0.$V" now/RAC-RS-PS5.zip --target "$(cat now/source)" --latest --title "Build $V (stable)" --notes-file notes.md
  page stable; gh release upload stable now/update.json --clobber
  gh release edit stable --prerelease --title "Build $V (stable channel)" --notes "Launchers that get the played builds read which one it is here: build $V." ;;
esac
