#!/bin/bash
# usage: build.sh host|ps5   -> $FSR_OUT/$1/libffx.a
set -e; cd "$(dirname "$0")"; T=$1; O="${FSR_OUT:-out}/$T"; mkdir -p "$O"
D="-DFFX_FSR3UPSCALER -DFFX_FI -DFFX_OF -DFFX_BACKEND_VK -DFFXDLL_VERSION_MAJOR=1 -DFFXDLL_VERSION_MINOR=0 -DFFXDLL_VERSION_PATCH=1 -DNDEBUG"
for f in EnumerateDeviceExtensionProperties GetPhysicalDeviceFeatures GetPhysicalDeviceFeatures2 GetPhysicalDeviceMemoryProperties GetPhysicalDeviceProperties GetPhysicalDeviceProperties2 GetDeviceProcAddr CreateBuffer; do R="$R -Dvk$f=ffxvk$f"; done
I="-Ishim -Itree/include -Itree/src -Igen"
if [ $T = ps5 ]; then CXX="$PS5_CXX"; AR=llvm-ar-18; X="$PS5_VK_INC -fno-exceptions -fno-rtti -fno-threadsafe-statics"; else CXX=g++; AR=ar; X="-fPIC"; fi
for s in $(find tree/src -name '*.cpp') shim/provider.cpp shim/vk_calls.cpp; do
  o=$O/$(basename $s .cpp).o; r="$R"; [ $s = shim/vk_calls.cpp ] && r=
  $CXX -std=c++17 ${DBG:--O2} -w $D $r $I $X -include shim/compat.h -c $s -o $o & 
  while [ $(jobs -r | wc -l) -ge $(nproc) ]; do wait -n; done
done; wait
rm -f $O/libffx.a; $AR rcs $O/libffx.a $O/*.o; ls -la $O/libffx.a
