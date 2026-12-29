#!/bin/bash
# What a build needs of Ubuntu 24.04. SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
sudo rm -rf /usr/share/dotnet /usr/local/lib/android /opt/ghc
for i in 1 2 3; do
  sudo apt-get update -q && sudo apt-get install -qy python3-pil clang-18 lld-18 llvm-18 llvm-18-dev libclang-18-dev libclc-18-dev llvm-spirv-18 libllvmspirvlib-18-dev libclang-cpp18-dev \
    spirv-tools glslang-tools bison flex ninja-build cmake ccache rsync wget unzip zip make pkg-config libelf-dev libexpat1-dev zlib1g-dev libzstd-dev libdrm-dev && break
  sleep 20
done
for t in clang clang++ ld.lld llvm-ar llvm-ranlib llvm-nm llvm-readelf llvm-objcopy llvm-objdump llvm-strip llvm-config; do sudo ln -sf "/usr/lib/llvm-18/bin/$t" "/usr/local/bin/$t"; done
sudo python3 -m pip install --break-system-packages -q meson==1.13.1 mako pyyaml packaging jinja2
# A library's download that has all but stopped is dropped, and tried again (one held a game up for twenty minutes).
git config --global http.lowSpeedLimit 50000; git config --global http.lowSpeedTime 30
