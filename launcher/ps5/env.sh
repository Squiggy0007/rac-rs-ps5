# The places build.sh puts everything (WORK), or your own. SPDX-License-Identifier: GPL-3.0-or-later
WORK="${WORK:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)/work}"
export PS5_VULKAN_DIR="${PS5_VULKAN_DIR:-$WORK/PS5_Vulkan}" RUFFLE5_DIR="${RUFFLE5_DIR:-$WORK/RUFFLE5}" PS5_SDL_DIR="${PS5_SDL_DIR:-$WORK/SDL}"
export PS5_PAYLOAD_SDK="$PS5_VULKAN_DIR/.deps/native/ps5-payload-sdk"
