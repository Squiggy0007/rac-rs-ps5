#!/bin/bash
# RAC-RS for PS5, from its sources. SPDX-License-Identifier: GPL-3.0-or-later
#   ./build.sh kit        the PS5 kit: SDK and graphics driver (once)
#   ./build.sh sources    RAC-RS at its pinned commit with the PS5 patch and this port's own files, and SDL
#   ./build.sh game rac1|rac2   Ratchet & Clank, Going Commando: work/rac-rs/ps5/build/rac1.bin, rac2.bin
#   ./build.sh launcher   work/launcher/racrs-launcher
#   ./build.sh app        the app with both: work/dist
# Everything goes to work/. Ubuntu 24.04 with the packages of .github/packages.sh, and Rust (pins.sh) with rust-src.
set -euo pipefail
R="$(cd "$(dirname "$0")" && pwd)"; . "$R/pins.sh"; . "$R/launcher/ps5/env.sh"; mkdir -p "$WORK"; J="${JOBS:-$(nproc)}"
export LLVM_CONFIG="${LLVM_CONFIG:-$(command -v llvm-config-18)}"
at() { [[ -d "$2/.git" ]] || git clone -q --filter=blob:none --no-checkout "$1" "$2"; git -C "$2" checkout -q "$3" 2>/dev/null || { git -C "$2" fetch -q origin "$3"; git -C "$2" checkout -q FETCH_HEAD; }; }
case "${1:?kit, sources, game, launcher or app}" in
kit)
  at https://github.com/mihawk-99/PS5_Vulkan.git "$WORK/PS5_Vulkan" "$PS5_VULKAN_COMMIT"; at https://github.com/TheUnwelcomed/RUFFLE5 "$WORK/RUFFLE5" "$RUFFLE5_COMMIT"
  if [[ ! -f "$WORK/PS5_Vulkan/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a" ]]; then
    for n in PS5_PayloadSDK PS5_Mesa; do [[ -d "$WORK/$n" ]] || git clone -q --filter=blob:none --no-checkout "https://github.com/mihawk-99/$n.git" "$WORK/$n"; done
    (cd "$WORK/PS5_Vulkan" && bash tools/setup-native-dependencies.sh && bash tools/build-radv.sh release)
  fi ;;
sources)
  G="$WORK/rac-rs"; [[ -d "$G/.git" ]] && git -C "$G" reset -q --hard
  at https://github.com/AsobiCodes/rac-rs "$G" "$RACRS_COMMIT"; git -C "$G" apply "$R/patches/rac-rs.patch"
  at https://github.com/AsobiCodes/rac-rs2 "$WORK/rac-rs2" "$RACRS2_COMMIT"
  for d in rac-rs/src/rac2 rac-rs/crates/rac2 rac-rs/assets/achievements_rc2; do rm -rf "$G/$d"; mkdir -p "$(dirname "$G/$d")"; cp -r "$WORK/rac-rs2/$d" "$G/$d"; done
  cp -r "$R/overlay/." "$G/"; mkdir -p "$G/oracle/rec"; rm -rf "$WORK/vendor"; cp -r "$R/vendor" "$WORK/vendor"
  S="$WORK/SDL"; [[ -d "$S/.git" ]] || git clone -q --depth 1 -b "$SDL_TAG" https://github.com/libsdl-org/SDL.git "$S"
  git -C "$S" reset -q --hard; git -C "$S" clean -qfd; git -C "$S" apply "$R/patches/sdl.patch" ;;
game)
  export PS5_CXX="$PS5_PAYLOAD_SDK/bin/prospero-clang++ -fno-plt -fno-stack-protector -ffunction-sections -fdata-sections -fno-builtin" PS5_VK_INC="-I$PS5_VULKAN_DIR/.deps/work/radv-src/include"
  export PS5_FFX_LIB="$WORK/fsr/ps5/libffx.a" FSR_OUT="$WORK/fsr"
  [[ -f "$PS5_FFX_LIB" ]] || bash "$R/fsr/build.sh" ps5
  JOBS="$J" PORT_BUILD="$(cat "$R/VERSION")" CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$WORK/rust}" bash "$WORK/rac-rs/ps5/build.sh" "${2:-rac1}" ;;
launcher)
  cc="$PS5_PAYLOAD_SDK/bin/prospero-clang"; mkdir -p "$WORK/launcher-parts"
  "$cc" -O2 -Wall -c "$R/launcher/ps5/shell/host_ps5.c" -o "$WORK/launcher-parts/host.o"; export LAUNCHER_EXTRA="$WORK/launcher-parts/host.o"
  cmake -S "$R/launcher" -B "$WORK/launcher" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$R/launcher/ps5/toolchain.cmake" ${EXTRA:-}
  rm -f "$WORK/launcher/racrs-launcher"; ninja -C "$WORK/launcher" -j "$J" racrs-launcher ;;
app) mkdir -p "$WORK/dist"; bash "$R/ps5/package.sh" "$WORK/dist" "$WORK/launcher/racrs-launcher" "$WORK/rac-rs/ps5/build/"rac{1,2}.bin ;;
esac
