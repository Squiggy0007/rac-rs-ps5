#!/bin/bash
# Puts the launcher together as a PS5 program. SPDX-License-Identifier: GPL-3.0-or-later   usage: link.sh TARGET INPUT...
# Shortened from RUFFLE5's build-title.sh (github.com/TheUnwelcomed/RUFFLE5); the link, the checks and the signing are its own.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; TARGET="$1"; shift; INPUTS=()
for a in "$@"; do case "$a" in -lpthread|-ldl|-lrt|-lm|-pthread|-lc|-lexecinfo) ;; *) INPUTS+=("$a") ;; esac; done
log() { echo "==> $*"; }; ok() { echo "   ok $*"; }; die() { echo "error: $*" >&2; exit 1; }
. "$HERE/env.sh"; KITROOT="${RUFFLE5_DIR:?path of a RUFFLE5 checkout}"; VK="$PS5_VULKAN_DIR"
LLVM_BIN="$(${LLVM_CONFIG:-llvm-config-18} --bindir)"; export PATH="$LLVM_BIN:$PATH"
RADV_ARCHIVE="$VK/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a"; SDK="$VK/.deps/native/ps5-payload-sdk"; export PS5_PAYLOAD_SDK="$SDK"
SYSROOT="$SDK/target"; STUBDIR="$SYSROOT/lib"; TCC="$SDK/bin/prospero-clang"; TCXX="$SDK/bin/prospero-clang++"; LLD="$SDK/bin/prospero-lld"
NM="$LLVM_BIN/llvm-nm"; READELF="$LLVM_BIN/llvm-readelf"; AR="$LLVM_BIN/llvm-ar"; OBJDUMP="$LLVM_BIN/llvm-objdump"
KIT="$KITROOT/ps5-rust-title"; M1="$KITROOT/ruffle-ps5-m1"; NATIVE="$KIT/native-app"
BUILD="$TARGET.ps5"; rm -rf "$BUILD"; mkdir -p "$BUILD/obj" "$BUILD/stubs"; TOOL="${PS5_NATIVE_TOOL:-$HERE/build/ps5-native-tool}"
if [[ ! -x "$TOOL" ]]; then mkdir -p "$(dirname "$TOOL")"; clang++ -std=c++20 -O2 -I "$VK/.deps/native/zlib/root/usr/include" "$NATIVE"/{native_app_builder,self_container,elf_object,sce_module_writer}.cpp "$VK/.deps/native/zlib/root/usr/lib/libz.a" -o "$TOOL"; fi
LIBC_PRX="$NATIVE/runtime/libc.prx"; (cd "$NATIVE/runtime" && sha256sum -c libc.prx.sha256 >/dev/null) || die "libc.prx differs from its pinned fingerprint"
T=(-O2 -Wall -fno-plt -fno-stack-protector -ffunction-sections -fdata-sections)
VERSION="$(cat "$HERE/../../VERSION")"; INPUTS+=(${LAUNCHER_EXTRA:-}); WRAPS=(--wrap=sysconf)
cc() { local s="$1" o="$2"; shift 2; "$TCC" -std=gnu11 "${T[@]}" "$@" -c "$s" -o "$BUILD/obj/$o.o"; }
cc "$M1/shim/ps5_shim.c" shim -DPS5_TITLE -w; cc "$M1/shim/execinfo_stub.c" execinfo; cc "$HERE/shell/dl_stubs.c" dl
"$AR" rcs "$BUILD/obj/libshim.a" "$BUILD"/obj/{shim,execinfo,dl}.o
cc "$HERE/shell/main.c" main -DPORT_BUILD="\"$VERSION\""; cc "$HERE/shell/libc_fixes.c" libc_fixes; cc "$HERE/shell/speed.c" speed -mavx2; cc "$HERE/shell/pack.c" pack; cc "$HERE/kit/threads.c" kit_threads -I"$HERE/kit"; cc "$HERE/kit/cxa.c" kit_cxa -I"$HERE/kit"
(cd "$BUILD/obj" && "$AR" p "$SDK/target/lib/libps5platform.a" memstream.o > kit_memstream.o) && llvm-objcopy --redefine-sym __wrap_fclose=kit_fclose --redefine-sym __wrap_fflush=kit_fflush "$BUILD/obj/kit_memstream.o"   # pack.c calls it
VKN="$VK/tooling/native"; [[ -f "$VKN/app_crt.cpp" ]] || VKN="$NATIVE"
for f in app_crt app_cpp_runtime; do "$TCXX" -std=c++20 "${T[@]}" -fno-exceptions -fno-rtti -c "$VKN/$f.cpp" -o "$BUILD/obj/$f.o"; done
"$AR" rcs "$BUILD/obj/libpthread.a" "$BUILD/obj/app_cpp_runtime.o"
for f in libc_ext evo_dns malloc_shim; do cc "$NATIVE/stubs/$f.c" $f -w; done
RUNTIME=("$BUILD"/obj/{malloc_shim,app_crt,app_cpp_runtime,libc_ext,evo_dns}.o); OBJS=("$BUILD"/obj/{main,speed,libc_fixes,pack,kit_threads,kit_cxa,kit_memstream}.o)
GAME=(); for f in "${INPUTS[@]}"; do case "$f" in *racrs-launcher.dir/src/main.cpp.o) llvm-objcopy --redefine-sym main=launcher_main "$f" "$BUILD/obj/launcher_main.o"; GAME+=("$BUILD/obj/launcher_main.o") ;; *) GAME+=("$f") ;; esac; done
[[ -f "$BUILD/obj/launcher_main.o" ]] || die "main.cpp.o is not among the inputs"
# the graphics driver's link recipe (PS5_Vulkan tools/radv-link.sh)
export PS5_CLANG="$LLVM_BIN/clang"; RES="$("$PS5_CLANG" --print-resource-dir)"
if [[ ! -f "$RES/lib/linux/libclang_rt.builtins-x86_64.a" && -f "$RES/lib/x86_64-unknown-linux-gnu/libclang_rt.builtins.a" ]]; then mkdir -p "$RES/lib/linux"; ln -sf ../x86_64-unknown-linux-gnu/libclang_rt.builtins.a "$RES/lib/linux/libclang_rt.builtins-x86_64.a"; fi
source "$VK/tools/radv-link.sh"; radv_link_recipe "$VK" "$SDK" "$RADV_ARCHIVE" || die "radv_link_recipe failed"
kept=(); for f in "${radv_link_flags[@]}"; do case "$f" in --defsym=getaddrinfo=*|--defsym=freeaddrinfo=*|--defsym=getnameinfo=*|--defsym=gai_strerror=*|--defsym=opendir=*|--defsym=readdir=*|--defsym=closedir=*|--defsym=access=*) ;; *) kept+=("$f") ;; esac; done; radv_link_flags=("${kept[@]}")   # the console's resolver (evo_dns.c) instead
PLATFORM="$SDK/target/lib/libps5platform.a"
# stubs for system modules the SDK has none for
UNDEF="$BUILD/undef.txt"; { for o in "${OBJS[@]}" "${RUNTIME[@]}" "$BUILD/obj/libshim.a" "${GAME[@]}" "$RADV_ARCHIVE" "$PLATFORM"; do "$NM" -u "$o" 2>/dev/null | grep -oE '\bsce[A-Z][A-Za-z0-9_]+' || true; done; } | sort -u > "$UNDEF"
STUBS=(); for base in libSceAgc libSceAgcDriver libSceKeyboard libSceMouse; do
  [[ "$base" != libSceAgc* && -f "$STUBDIR/$base.so" ]] && continue
  pre="sce${base#libSce}"; skip='^$'; [[ $base == libSceAgc ]] && skip='^sceAgcDriver'
  { grep "^$pre" "$UNDEF" | grep -v "$skip" | sed 's/.*/void &(void){}/'; } > "$BUILD/stubs/$base.c" || true
  [[ -s "$BUILD/stubs/$base.c" ]] || continue
  "$TCC" -shared -nostdlib -nodefaultlibs -fPIC -Wl,-soname,"$base.sprx" -o "$BUILD/stubs/$base.so" "$BUILD/stubs/$base.c"; STUBS+=("$BUILD/stubs/$base.so"); done
SDK_STUBS=(); for so in "$STUBDIR"/*.so; do case "$(basename "$so")" in libkernel_web.so|libScePosixForWebKit.so|libkernel_sys.so) ;; *) SDK_STUBS+=("$so") ;; esac; done
mkdir -p "$BUILD/libc"; (cd "$BUILD/libc" && "$AR" x "$SYSROOT/lib/libc.a" && rm -f mman.o mount.o syscalls.o && "$AR" rcs "$BUILD/obj/libc_title.a" ./*.o)   # without its raw system calls
printf 'int ps5_import_count(void) { return 0; }\nconst char *ps5_import_null(int i) { (void)i; return 0; }\n' > "$BUILD/obj/check0.c"; "$TCC" -O1 -fPIC -c "$BUILD/obj/check0.c" -o "$BUILD/obj/check0.o"
ELF="$BUILD/llvm-pie.elf"
PACKED=(); for f in open close read lseek pread fstat stat mkdir rmdir unlink rename fopen remove chmod ftruncate isatty fsync \
  fread fwrite fseek fseeko ftell ftello rewind feof ferror clearerr fgetc getc ungetc fgets fileno setvbuf __srget; do PACKED+=("--wrap=$f"); done; for f in opendir readdir closedir access; do PACKED+=("--defsym=$f=pack_$f"); done   # shell/pack.c
link_app() {
  "$LLD" -T "$NATIVE/ps5-pie.ld" --eh-frame-hdr --allow-multiple-definition --no-dynamic-linker -z nodynamic-undefined-weak --gc-sections -u _Unwind_Backtrace \
    --wrap=ioctl --wrap=write --wrap=writev --wrap=clock_gettime --wrap=pthread_set_name_np --wrap=sigaction --wrap=exit --wrap=lstat "${PACKED[@]}" "${WRAPS[@]}" "${radv_link_flags[@]}" \
    --version-script "$NATIVE/app-symbols.map" --exclude-libs=ALL --error-limit=0 -L "$BUILD/obj" -e _start -o "$ELF" \
    "${RUNTIME[@]}" "${OBJS[@]}" "$@" "${STUBS[@]}" --start-group "${GAME[@]}" "$BUILD/obj/libshim.a" --end-group \
    "$SYSROOT/lib/libc++.a" "$SYSROOT/lib/libc++abi.a" "$SYSROOT/lib/libunwind.a" "${radv_link_inputs[@]}" \
    --as-needed "${SDK_STUBS[@]}" "${STUBS[@]}" --start-group "$BUILD/obj/libc_title.a" --end-group 2> "$BUILD/link.log"
}
log "linking"
if ! link_app "$BUILD/obj/check0.o"; then grep -oE "undefined symbol: .*" "$BUILD/link.log" | sort | uniq -c | sort -rn | head -80; grep -v "undefined symbol\|>>>" "$BUILD/link.log" | sort -u | head -20; die "link failed ($BUILD/link.log)"; fi
# Every system function the app uses is looked at when it starts: the console leaves a missing one empty without a word.
IMPORTS="$BUILD/imports.txt"; "$READELF" --dyn-syms "$ELF" | awk '$7=="UND" && $8!="" {print $8}' | sed 's/@.*//' | sort -u > "$IMPORTS"
python3 - "$IMPORTS" "$BUILD/obj/check.c" <<'PY'
import sys
names = [n for n in open(sys.argv[1]).read().split() if not n.startswith("ps5_import")]
i = lambda n: n.replace('@', '_').replace('.', '_')
c = ['extern void %s(void) __asm__("%s") __attribute__((weak));' % (i(n), n) for n in names]
c += ["static const void *const s_addr[] = {"] + [" (const void *)&%s," % i(n) for n in names] + ["};", "static const char *const s_name[] = {"] + [' "%s",' % n for n in names] + ["};"]
c += ["int ps5_import_count(void) { return %d; }" % len(names), "const char *ps5_import_null(int i) { return s_addr[i] ? 0 : s_name[i]; }"]
open(sys.argv[2], "w").write("\n".join(c) + "\n")
PY
"$TCC" -O1 -fPIC -w -c "$BUILD/obj/check.c" -o "$BUILD/obj/check.o"; link_app "$BUILD/obj/check.o" || { tail -30 "$BUILD/link.log"; die "second link failed"; }
ok "linked $(stat -c %s "$ELF") bytes, $(wc -l < "$IMPORTS") system functions"
if "$READELF" -d "$ELF" | grep NEEDED | grep -E 'libkernel_|PosixForWebKit'; then die "the app uses a kernel library apps may not use"; fi
if "$READELF" -l "$ELF" | grep -q TLS; then die "the program has a TLS segment"; fi
"$NM" -D --defined-only "${SDK_STUBS[@]}" "${STUBS[@]}" 2>/dev/null | awk 'NF==3{print $3}' | sort -u > "$BUILD/exports.txt"
missing="$(comm -23 "$IMPORTS" "$BUILD/exports.txt" | grep -v '^ps5_import' || true)"; [[ -z "$missing" ]] || { echo "$missing"; die "functions no console library has"; }
raw="$("$OBJDUMP" -d --no-show-raw-insn "$ELF" | awk '/^[0-9a-f]+ <.*>:$/{f=$2} /[[:space:]](syscall|sysenter)$/{print f}' | sort -u | tr '\n' ' ')"; [[ -z "$raw" ]] || die "raw system calls: $raw"
ok "every system function exists; no raw system calls"
python3 "$HERE/tools/scrub-paths.py" --prefix "$HOME" --prefix "$HERE" "$ELF" || true
S=(); for so in "${STUBS[@]}"; do S+=(--stub "$so"); done
"$TOOL" link --in "$ELF" --out "$BUILD/eboot.elf" --stub-dir "$STUBDIR" "${S[@]}" --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf
"$TOOL" self --sign --in "$BUILD/eboot.elf" --out "$BUILD/eboot.bin" --magic 0x1D3D154F; "$TOOL" self --inspect --file "$BUILD/eboot.bin"
cp "$LIBC_PRX" "$BUILD/libc.prx"; cp "$BUILD/eboot.bin" "$TARGET"
