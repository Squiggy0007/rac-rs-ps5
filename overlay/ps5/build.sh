#!/usr/bin/env bash
# Builds a game of rac-rs as a program for the PS5: build.sh [rac1|rac2] makes build/rac1.bin or rac2.bin. SPDX-License-Identifier: GPL-3.0-or-later
# Shortened from RUFFLE5's build-title.sh (github.com/TheUnwelcomed/RUFFLE5); the link, checks and signing are its own.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; cd "$HERE"
log() { echo "==> $*"; }; ok() { echo "   ok $*"; }; die() { echo "error: $*" >&2; exit 1; }
need() { [[ -e "$1" ]] || die "$2"; }
GAME="${1:-rac1}"; case "$GAME" in rac1) FEATURE=game1; DATA_DIR=/data/rac-ps5 ;; rac2) FEATURE=game2; DATA_DIR=/data/rac-ps5/rac2 ;; *) die "no such game: $GAME" ;; esac
KITROOT="${RUFFLE5_DIR:?path of a RUFFLE5 checkout}"; VK="${PS5_VULKAN_DIR:?path of PS5_Vulkan}"; JOBS="${JOBS:-2}"
export LLVM_CONFIG="${LLVM_CONFIG:-$(command -v llvm-config-18)}"; LLVM_BIN="$("$LLVM_CONFIG" --bindir)"; export PATH="$LLVM_BIN:$PATH"
RADV_ARCHIVE="$VK/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a"; need "$RADV_ARCHIVE" "build the driver first"
SDK="$VK/.deps/native/ps5-payload-sdk"; export PS5_PAYLOAD_SDK="$SDK"
SYSROOT="$SDK/target"; STUBDIR="$SYSROOT/lib"
TCC="$SDK/bin/prospero-clang"; TCXX="$SDK/bin/prospero-clang++"; LLD="$SDK/bin/prospero-lld"
NM="$LLVM_BIN/llvm-nm"; READELF="$LLVM_BIN/llvm-readelf"; AR="$LLVM_BIN/llvm-ar"; OBJDUMP="$LLVM_BIN/llvm-objdump"
KIT="$KITROOT/ps5-rust-title"; M1="$KITROOT/ruffle-ps5-m1"; NATIVE="$KIT/native-app"; TOOL="$HERE/build/host/ps5-native-tool"
mkdir -p build/host
if [[ ! -x "$TOOL" ]]; then clang++ -std=c++20 -O2 -I "$VK/.deps/native/zlib/root/usr/include" "$NATIVE"/{native_app_builder,self_container,elf_object,sce_module_writer}.cpp "$VK/.deps/native/zlib/root/usr/lib/libz.a" -o "$TOOL"; fi
LIBC_PRX="$NATIVE/runtime/libc.prx"; (cd "$NATIVE/runtime" && sha256sum -c libc.prx.sha256 >/dev/null) || die "libc.prx differs from its pinned fingerprint"
MODULE_SDK=0x02000009; COMPANION_SDK=0x08050001; FSELF_MAGIC=0x1D3D154F
TFLAGS=(-fno-plt -fno-stack-protector -ffunction-sections -fdata-sections)
BUILD="$HERE/build"; rm -rf "$BUILD/obj" "$BUILD/stubs"; mkdir -p "$BUILD/obj" "$BUILD/stubs"
export RUSTC_BOOTSTRAP=1
STDFS="$(rustc --print sysroot)/lib/rustlib/src/rust/library/std/src/sys/fs/unix.rs"
sed -i 's/d_ino: (\*entry_ptr)\.d_fileno,/d_ino: (*entry_ptr).d_fileno as u64,/' "$STDFS"   # FreeBSD 11 directory entries
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$HERE/../build-ps5}" RUSTFLAGS_EXTRA=
capture() { printf '%s\n' "$@" > "$LINK_ARGS_OUT"; "$LLD" "$@"; }
log "Rust"; (cd .. && cargo build --release -j "$JOBS" -p rac-ps5 --no-default-features --features "$FEATURE")
RUST_A="$CARGO_TARGET_DIR/x86_64-sie-ps5/release/librac_ps5.a"; need "$RUST_A" "no Rust library"
"$TCC" -O2 -Wall -DPS5_TITLE "${TFLAGS[@]}" -c "$M1/shim/ps5_shim.c" -o "$BUILD/obj/ps5_shim_title.o"
"$TCC" -O2 -Wall "${TFLAGS[@]}" -c "$M1/shim/execinfo_stub.c" -o "$BUILD/obj/execinfo_stub.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$HERE/shell/dl_stubs.c" -o "$BUILD/obj/dl_stubs.o"
"$AR" rcs "$BUILD/obj/libps5shim_title.a" "$BUILD/obj/ps5_shim_title.o" "$BUILD/obj/execinfo_stub.o" "$BUILD/obj/dl_stubs.o"
# AMD's FSR 3.1 from its source (fsr/build.sh)
FFX="${PS5_FFX_LIB:?path of libffx.a}"; need "$FFX" "run fsr/build.sh ps5 first"
RUST_LIBS=("$RUST_A" "$BUILD/obj/libps5shim_title.a" "$FFX")
log "compiling the shell and the native-app runtime"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -DPORT_BUILD="\"${PORT_BUILD:-?}\"" -DDATA_DIR="\"$DATA_DIR\"" -c "$HERE/shell/main.c" -o "$BUILD/obj/main.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$HERE/shell/pad.c" -o "$BUILD/obj/pad.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$HERE/shell/libc_fixes.c" -o "$BUILD/obj/libc_fixes.o"
# USB keyboard + mouse (src/hid.rs) and the import lookup src/cpu.rs uses; imports libSceSysmodule only
VKNATIVE="$VK/tooling/native"; [[ -f "$VKNATIVE/app_crt.cpp" ]] || VKNATIVE="$NATIVE"
"$TCXX" -std=c++20 -O2 -fno-exceptions -fno-rtti "${TFLAGS[@]}" -c "$VKNATIVE/app_crt.cpp" -o "$BUILD/obj/app_crt.o"
"$TCXX" -std=c++20 -O2 -fno-exceptions -fno-rtti "${TFLAGS[@]}" -c "$VKNATIVE/app_cpp_runtime.cpp" -o "$BUILD/obj/app_cpp_runtime.o"
# libunwind.a names "pthread" as a dependent library; the console's pthreads come from libkernel.
"$AR" rcs "$BUILD/obj/libpthread.a" "$BUILD/obj/app_cpp_runtime.o"
"$TCC" -std=gnu11 -O2 -w "${TFLAGS[@]}" -c "$NATIVE/stubs/libc_ext.c" -o "$BUILD/obj/libc_ext.o"
"$TCC" -std=gnu11 -O2 -w "${TFLAGS[@]}" -c "$NATIVE/stubs/evo_dns.c" -o "$BUILD/obj/evo_dns.o"
"$TCC" -std=gnu11 -O2 -w "${TFLAGS[@]}" -c "$NATIVE/stubs/malloc_shim.c" -o "$BUILD/obj/malloc_shim.o"
# malloc_shim first as in the kit; with the platform's --wrap=malloc it is only the __real_ fallback
RUNTIME_OBJS=("$BUILD/obj/malloc_shim.o" "$BUILD/obj/app_crt.o" "$BUILD/obj/app_cpp_runtime.o"
              "$BUILD/obj/libc_ext.o" "$BUILD/obj/evo_dns.o")
# (evo_dns.c's log, evo_boot_log, is shell/main.c's since V10: into ruffle.log, not the kit's boot.log)
"$TCC" -std=gnu11 -O2 -Wall -mavx2 "${TFLAGS[@]}" -DDATA_DIR="\"$DATA_DIR\"" -c "$HERE/shell/speed.c" -o "$BUILD/obj/speed.o"
"$TCC" -std=gnu11 -O2 -Wall -Wno-incompatible-library-redeclaration -mavx2 -fno-builtin "${TFLAGS[@]}" -c "$HERE/shell/mem.c" -o "$BUILD/obj/mem.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$HERE/shell/driver.c" -o "$BUILD/obj/driver.o"
"$TCC" -std=gnu11 -O2 -Wall "${TFLAGS[@]}" -c "$HERE/shell/stacks.c" -o "$BUILD/obj/stacks.o"
OBJS=("$BUILD/obj/stacks.o" "$BUILD/obj/driver.o" "$BUILD/obj/mem.o" "$BUILD/obj/main.o" "$BUILD/obj/speed.o" "$BUILD/obj/pad.o" "$BUILD/obj/libc_fixes.o")

# --- 4. the RADV link recipe (PS5_Vulkan tools/radv-link.sh) ----------------------------------------
export PS5_CLANG="$LLVM_BIN/clang"        # for Clang's builtins archive (__emutls_get_address)
# The recipe names the builtins by their classic path (lib/linux/libclang_rt.builtins-x86_64.a, as
# Debian's clang lays them out); the LLVM release tarball uses the per-target layout. Same archive.
RES="$("$PS5_CLANG" --print-resource-dir)"
if [[ ! -f "$RES/lib/linux/libclang_rt.builtins-x86_64.a" && -f "$RES/lib/x86_64-unknown-linux-gnu/libclang_rt.builtins.a" ]]; then
    mkdir -p "$RES/lib/linux"
    ln -sf ../x86_64-unknown-linux-gnu/libclang_rt.builtins.a "$RES/lib/linux/libclang_rt.builtins-x86_64.a"
    ok "builtins: the tarball's per-target libclang_rt.builtins.a linked under the name radv-link.sh expects"
fi
# shellcheck source=/dev/null
source "$VK/tools/radv-link.sh"
radv_link_recipe "$VK" "$SDK" "$RADV_ARCHIVE" || die "radv_link_recipe failed (missing input above)"
# V10: not the platform layer's name lookups. Its ps5_getaddrinfo answers EAI_FAIL whatever it is
# asked (SDK fork platform/src/libc.c), and the recipe's --defsym bound getaddrinfo to it over the
# console-resolver one evo_dns.o defines: every lookup the title made failed. The recipe's local map
# keeps naming these two, so evo_dns.o's definitions stay local (never exported) as before.
dns_bound=(); kept_flags=()
for f in "${radv_link_flags[@]}"; do
    case "$f" in
        --defsym=getaddrinfo=*|--defsym=freeaddrinfo=*|--defsym=getnameinfo=*|--defsym=gai_strerror=*) dns_bound+=("$f") ;;
        *) kept_flags+=("$f") ;;
    esac
done
radv_link_flags=("${kept_flags[@]}")
if [[ ${#dns_bound[@]} -gt 0 ]]; then ok "name lookups: the console's resolver (evo_dns.c), not the recipe's ${dns_bound[*]}"; fi
PLATFORM="$SDK/target/lib/libps5platform.a"
ok "RADV link: ${#radv_link_inputs[@]} inputs, ${#radv_link_flags[@]} flags (wraps + ps5_* bindings)"

# --- 5. PRX import stubs for system modules the SDK has no link stub for -----------------------------
# AGC: RADV's command processor imports (libSceAgc / libSceAgcDriver), as PS5_Vulkan's titles stub them.
UNDEF="$BUILD/obj-undef.txt"
for o in "${OBJS[@]}" "${RUNTIME_OBJS[@]}" "${RUST_LIBS[@]}" "$RADV_ARCHIVE" "$PLATFORM"; do
    "$NM" -u "$o" 2>/dev/null | grep -oE '\bsce[A-Za-z0-9_]+' || true
done | sort -u > "$UNDEF"
PRX_STUB_SOS=()
# libSceKeyboard / libSceMouse (1.000.023, shell/hid.c V3): imported directly, as Ruffle-Flash-PS5
# and ProsperoLight do; the SDK's own stub is used when it has one (it has libSceKeyboard, not
# libSceMouse).
for base in libSceVideodec2 libSceAudiodec libSceAgc libSceAgcDriver libSceCommonDialog libSceWebBrowserDialog \
            libSceKeyboard libSceMouse; do
    case "$base" in libSceKeyboard|libSceMouse) [[ -f "$STUBDIR/$base.so" ]] && continue ;; esac
    csrc="$BUILD/stubs/$base.c"; : > "$csrc"
    while read -r s; do
        case "$base" in
            libSceKeyboard) [[ "$s" == sceKeyboard* ]] || continue ;;
            libSceMouse)    [[ "$s" == sceMouse* ]] || continue ;;
            libSceAgcDriver) [[ "$s" == sceAgcDriver* ]] || continue ;;
            libSceAgc)       [[ "$s" == sceAgc* && "$s" != sceAgcDriver* ]] || continue ;;
            libSceVideodec2) [[ "$s" == sceVideodec2* ]] || continue ;;
            libSceAudiodec)  [[ "$s" == sceAudiodec* ]] || continue ;;
            libSceCommonDialog) [[ "$s" == sceCommonDialog* ]] || continue ;;
            libSceWebBrowserDialog) [[ "$s" == sceWebBrowserDialog* ]] || continue ;;
        esac
        echo "void $s(void){}" >> "$csrc"
    done < "$UNDEF"
    [[ -s "$csrc" ]] || continue
    so="$BUILD/stubs/$base.so"
    "$TCC" -shared -nostdlib -nodefaultlibs -fPIC -Wl,-soname,"$base.sprx" -o "$so" "$csrc"
    PRX_STUB_SOS+=("$so")
    printf '   %-28s %s syms\n' "$base.sprx" "$(wc -l < "$csrc")"
done
ok "sce* imports: $(wc -l < "$UNDEF") ($(tr '\n' ' ' < "$UNDEF"))"

# --- 6. link (the kit's line + the RADV recipe) ---------------------------------------------------------
log "linking"
CXX_RUNTIME=("$SYSROOT/lib/libc++.a" "$SYSROOT/lib/libc++abi.a" "$SYSROOT/lib/libunwind.a")
# SDK link stubs, minus the WebKit-process and system-process kernel variants: apps import libkernel only.
SDK_STUBS=()
for so in "$STUBDIR"/*.so; do
    case "$(basename "$so")" in libkernel_web.so|libScePosixForWebKit.so|libkernel_sys.so) continue ;; esac
    SDK_STUBS+=("$so")
done
# libc.a without its raw-syscall members (a title may not execute the syscall instruction)
LIBC_TITLE="$BUILD/obj/libc_title.a"
rm -rf "$BUILD/libc-title"; mkdir -p "$BUILD/libc-title"
(cd "$BUILD/libc-title" && "$AR" x "$SYSROOT/lib/libc.a" && rm -f mman.o mount.o syscalls.o && "$AR" rcs "$LIBC_TITLE" ./*.o)
LINK_LOG="$BUILD/link.log"
printf 'int ps5_import_count(void) { return 0; }\nconst char *ps5_import_null(int i) { (void)i; return 0; }\n' > "$BUILD/obj/import_check0.c"
"$TCC" -std=gnu11 -O1 -fPIC -w "${TFLAGS[@]}" -c "$BUILD/obj/import_check0.c" -o "$BUILD/obj/import_check0.o"
link_app() {
    local LLDX="$LLD"; [[ -n "${LINK_ARGS_OUT:-}" ]] && LLDX=capture
    # The kit's line (--allow-multiple-definition for evo_dns's resolver names; --wrap=ioctl for
    # std's set_nonblocking → SO_NBIO) with the RADV recipe's wraps/bindings and inputs spliced in:
    # the archive whole, then libc++/libc++abi/libunwind + builtins + the platform layer as a group.
    # --no-dynamic-linker (+ -z nodynamic-undefined-weak, the name newer lld gives the same rule):
    # Mesa's dispatch tables name every Vulkan entry point through a weak reference, hundreds of
    # which nothing defines (vk_common_*, wsi_*); without this lld exports each as a dynamic import
    # and the converter refuses them. With it they resolve to 0 at link time, as PS5_Vulkan's and
    # PS5_RetroArch's titles link (tools/check-driver.sh, build-title.sh). std's weak references
    # (posix_spawn_file_actions_addchdir_np) resolve the same way.
    "$LLDX" -T "$NATIVE/ps5-pie.ld" --eh-frame-hdr --allow-multiple-definition \
        --no-dynamic-linker -z nodynamic-undefined-weak \
        --wrap=ioctl --wrap=write --wrap=writev --wrap=clock_gettime --wrap=sysconf --wrap=cpuset_getaffinity --wrap=radv_ps5_sleep_us --wrap=pthread_set_name_np \
        --wrap=pthread_attr_setstacksize --wrap=sceAgcDriverSubmitDcb --wrap=sceAgcSuspendPoint --wrap=sceVideoOutWaitVblank --wrap=sceVideoOutSubmitFlip --wrap=sceVideoOutConfigureOutput --wrap=fprintf --wrap=vfprintf "${radv_link_flags[@]}" \
        --version-script "$NATIVE/app-symbols.map" --exclude-libs=ALL --error-limit=0 \
        -L "$BUILD/obj" -e _start -o "$BUILD/llvm-pie.elf" \
        "${RUNTIME_OBJS[@]}" "${OBJS[@]}" "$@" "${PRX_STUB_SOS[@]}" \
        --start-group "${RUST_LIBS[@]}" --end-group "${CXX_RUNTIME[@]}" \
        "${radv_link_inputs[@]}" \
        --as-needed "${SDK_STUBS[@]}" "${PRX_STUB_SOS[@]}" \
        --start-group "$LIBC_TITLE" --end-group \
        2> "$LINK_LOG"
}
if ! link_app "$BUILD/obj/import_check0.o"; then
    grep -oE "undefined symbol: .*" "$LINK_LOG" | sed 's/^undefined symbol: //' | sort -u > "$BUILD/undefined-symbols.txt" || true
    if [[ -s "$BUILD/undefined-symbols.txt" ]]; then
        echo "   $(wc -l < "$BUILD/undefined-symbols.txt") undefined symbols (build/undefined-symbols.txt):"
        head -60 "$BUILD/undefined-symbols.txt" | sed 's/^/     /'
    else tail -30 "$LINK_LOG"; fi
    die "link failed — send me build/undefined-symbols.txt or the lines above"
fi
# Runtime import check: the loader binds an import the console does not export to NULL, silently.
# Relink with a table of every import; the shell can toast the NULL ones at start. The imports are
# what the converter sees: the undefined entries of the dynamic symbol table (not nm's static
# table, where Mesa's unresolved weak entry points still appear as 'w').
IMPORTS="$BUILD/imports.txt"
"$READELF" --dyn-syms "$BUILD/llvm-pie.elf" | awk '$7=="UND" && $8!="" {print $8}' | sed 's/@.*//' | sort -u > "$IMPORTS"
python3 - "$IMPORTS" "$BUILD/obj/import_check.c" <<'PY'
import sys
names = [n for n in open(sys.argv[1]).read().split() if n and not n.startswith("ps5_import")]
c = ["/* generated by build-title.sh: every import of the eboot */"]
c += ["extern void %s(void) __asm__(\"%s\") __attribute__((weak));" % (n.replace('@','_').replace('.','_'), n) for n in names]
c += ["static const void *const s_addr[] = {"] + ["    (const void *)&%s," % n.replace('@','_').replace('.','_') for n in names] + ["};"]
c += ["static const char *const s_name[] = {"] + ['    "%s",' % n for n in names] + ["};"]
c += ["int ps5_import_count(void) { return %d; }" % len(names),
      "const char *ps5_import_null(int i) { return s_addr[i] ? 0 : s_name[i]; }"]
open(sys.argv[2], "w").write("\n".join(c) + "\n")
PY
"$TCC" -std=gnu11 -O1 -fPIC -w "${TFLAGS[@]}" -c "$BUILD/obj/import_check.c" -o "$BUILD/obj/import_check.o"
link_app "$BUILD/obj/import_check.o" || { tail -30 "$LINK_LOG"; die "relink with the import check failed"; }
ok "linked $(stat -c %s "$BUILD/llvm-pie.elf") bytes, $(wc -l < "$IMPORTS") imports"
# V10: getaddrinfo is evo_dns.c's (it imports the console's resolver), not the platform's stand-in.
SYMS="$("$NM" "$BUILD/llvm-pie.elf" 2>/dev/null || true)"
gai_at="$(awk '$3=="getaddrinfo"{print $1; exit}' <<<"$SYMS")"
p5_gai_at="$(awk '$3=="ps5_getaddrinfo"{print $1; exit}' <<<"$SYMS")"
[[ -n "$gai_at" ]] || die "the image has no getaddrinfo"
[[ "$gai_at" != "$p5_gai_at" ]] || die "getaddrinfo is the platform layer's ps5_getaddrinfo: every name lookup would fail"
grep -qx sceNetResolverStartNtoa "$IMPORTS" || die "the image does not import sceNetResolverStartNtoa: the console resolver (evo_dns.c) is not linked"
ok "getaddrinfo at 0x$gai_at is the console resolver's (imports sceNetResolverStartNtoa)"
if "$READELF" -d "$BUILD/llvm-pie.elf" | grep NEEDED | grep -E 'libkernel_|PosixForWebKit'; then
    die "the app imports a kernel variant (above): it would die before main"
fi
"$READELF" -d "$BUILD/llvm-pie.elf" | grep NEEDED | sed 's/^ */   /'
if "$READELF" -l "$BUILD/llvm-pie.elf" | grep -q 'TLS'; then die "the ELF has a TLS segment"; fi
# every import must be something a library THIS title links exports: the SDK stubs (minus the
# kernel variants) and the generated AGC stubs
"$NM" -D --defined-only "${SDK_STUBS[@]}" "${PRX_STUB_SOS[@]}" 2>/dev/null | awk 'NF==3{print $3}' | sort -u > "$BUILD/sdk-exports.txt"
if missing=$(comm -23 "$IMPORTS" "$BUILD/sdk-exports.txt" | grep -v '^ps5_import'); [[ -n "$missing" ]]; then
    echo "   imports no linked library exports (the loader would bind them to NULL):"; echo "$missing" | sed 's/^/     /'
    die "unexported imports — send me the list above"
fi
ok "import check: all $(wc -l < "$IMPORTS") imports are exported by the title's libraries"
# No raw syscalls: a title that executes the syscall instruction dies (SYSTEM_ILLEGAL_FUNCTION_CALL).
if [[ -x "$OBJDUMP" ]]; then
    rawfns=$("$OBJDUMP" -d --no-show-raw-insn "$BUILD/llvm-pie.elf" | awk '/^[0-9a-f]+ <.*>:$/{f=$2} /[[:space:]](syscall|sysenter)$/{print f}' | sort -u | tr '\n' ' ')
    if [[ -n "$rawfns" ]]; then
        echo "   functions that execute a raw syscall (illegal in a title): $rawfns"
        die "raw syscalls in the image — send me the function names above"
    fi
    ok "no raw syscall instructions in the image"
fi

# --- convert, sign, assemble
python3 tools/scrub-paths.py --prefix "$HOME" --prefix "$HERE" "$BUILD/llvm-pie.elf" || true
CONV_STUB_ARGS=(); for so in "${PRX_STUB_SOS[@]}"; do CONV_STUB_ARGS+=(--stub "$so"); done
"$TOOL" link --in "$BUILD/llvm-pie.elf" --out "$BUILD/eboot.elf" --stub-dir "$STUBDIR" "${CONV_STUB_ARGS[@]}" --module-sdk "$MODULE_SDK" --companion-sdk "$COMPANION_SDK" --file-name eboot.elf
"$TOOL" self --sign --in "$BUILD/eboot.elf" --out "$BUILD/$GAME.bin" --magic "$FSELF_MAGIC"
"$TOOL" self --inspect --file "$BUILD/$GAME.bin"
