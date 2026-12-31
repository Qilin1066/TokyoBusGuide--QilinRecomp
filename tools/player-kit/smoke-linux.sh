#!/bin/sh
# Checks a built Linux download as a player would get it, without a disc
# and without starting the launcher's window or the game, as Toy Commander's
# and Rhythm Heaven Fever's:
#   tools/player-kit/smoke-linux.sh <download.tar.gz> [oldest glibc, default 2.35]
#
# Unpacks it into an empty folder, then: the layout and kit/files.txt (both
# ways); the bundled zig runs, and with build-flags.txt as the launcher
# reads it ($kit, the native line) compiles, links and runs a small C++23
# program; the kit's library links into a game program with empty function
# tables (tools/player-kit/link_check.cpp, as the launcher links the lifted
# code), which started without a folder stops at once with its usage; the
# recompiler starts and answers identify's contract; and the launcher, the
# recompiler and that program need nothing newer than the given glibc, and
# no C++ or SDL library from the system.
# QILIN_ARM64_BASELINE_TEST=1 also runs the compiled program and the stand-in
# game under QEMU's Cortex-A53 (no SVE, no LSE), so an ARM build runner's
# extensions cannot hide a CPU target in the player's compile, or in the C++
# libraries zig builds at link time, that a player's computer lacks (18
# Wheeler's check).
set -eu
[ $# -ge 1 ] && [ $# -le 2 ] || { echo "usage: tools/player-kit/smoke-linux.sh <download.tar.gz> [oldest glibc]" >&2; exit 2; }
tarball=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
floor=${2:-2.35}
here=$(cd "$(dirname "$0")" && pwd)
. "$here/smoke-flags.sh"
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
fail() { echo "smoke test: $*" >&2; exit 1; }

mkdir "$scratch/unpacked"
tar -xzf "$tarball" -C "$scratch/unpacked"
set -- "$scratch"/unpacked/*
[ $# -eq 1 ] && [ -d "$1" ] || fail "the download should hold one folder"
top=$1
kit="$top/kit"
# The kit's text files as the launcher reads them (kit_text.hpp): `name = value`, spaces around '=' allowed, a later
# line wins.
setting() {  # <file> <name>
    [ -f "$1" ] || fail "no ${1#"$top"/}"
    smoke_flag_value "$2" "$1" || true
}
title=$(setting "$kit/game.txt" title)
exe=$(setting "$kit/games/tokyobus1.txt" exe)
[ -n "$title" ] && [ -n "$exe" ] || fail "kit/game.txt has no title or kit/games/tokyobus1.txt no exe"
[ "$(setting "$kit/game.txt" games)" = 'tokyobus1; tokyobus2' ] || fail "game.txt doesn't name both games"
[ "$(setting "$kit/games/tokyobus2.txt" exe)" = tokyobus_tbg2 ] || fail "kit/games/tokyobus2.txt: exe"
case $exe in *.exe) fail "game.txt's exe is $exe: no .exe on Linux" ;; esac
[ "$(setting "$kit/game.txt" compiler)" = toolchain/zig/zig ] && [ "$(setting "$kit/game.txt" compiler_args)" = c++ ] ||
    fail "game.txt doesn't name zig as the compiler"
[ "$(setting "$kit/game.txt" input)" = file ] && [ "$(setting "$kit/game.txt" input_extensions)" = iso,bin,cue ] ||
    fail "game.txt's input doesn't allow .iso, .bin and .cue files"
for f in "Play $title" README.txt kit/qilin kit/build-flags.txt kit/files.txt kit/VERSION kit/icon.png kit/toolchain/zig/zig \
         kit/include/qilin/rt/ee.hpp kit/include/qilin/rt/vu.hpp kit/lib/libtokyobus_libs.a; do
    [ -f "$top/$f" ] || fail "no $f"
done
for f in "Play $title" kit/qilin kit/toolchain/zig/zig; do [ -x "$top/$f" ] || fail "$f isn't executable"; done
ls "$kit"/lib/lib*_kit.a > /dev/null || fail "no kit/lib/lib<game>_kit.a"
[ -n "$(ls "$top/LICENSES")" ] || fail "LICENSES is empty"
for f in zig/LICENSE zig/lib/libcxx/LICENSE.TXT SDL3/LICENSE.txt "Dear ImGui/LICENSE.txt" volk/LICENSE.md Vulkan-Headers/LICENSES/Apache-2.0.txt Vulkan-Headers/LICENSES/MIT.txt FreeType/FTL.TXT; do
    [ -s "$top/LICENSES/$f" ] || fail "no LICENSES/$f"
done
head -c 8 "$kit/icon.png" | od -An -tx1 | tr -d ' \n' | grep -q '^89504e470d0a1a0a$' || fail "kit/icon.png isn't a PNG"
# files.txt names every file, and only those.
(cd "$top" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) > "$scratch/present.txt"
LC_ALL=C sort "$kit/files.txt" > "$scratch/listed.txt"
cmp -s "$scratch/present.txt" "$scratch/listed.txt" || { diff "$scratch/listed.txt" "$scratch/present.txt" | head -20; fail "kit/files.txt doesn't match the files"; }
echo "layout: ok ($(wc -l < "$kit/files.txt") files)"

# zig, with a cache of its own, as on a player's computer the first time.
export ZIG_GLOBAL_CACHE_DIR="$scratch/zig-cache" ZIG_LOCAL_CACHE_DIR="$scratch/zig-cache"
zig="$kit/toolchain/zig/zig"
# (Not piped straight into head: a zig that doesn't run would pass unnoticed.)
zig_version=$("$zig" c++ --version) || fail "the bundled zig doesn't run"
printf '%s\n' "$zig_version" | head -1

# build-flags.txt as the launcher reads it (build.cpp): `name = value`, $kit the kit.
flags_file="$kit/build-flags.txt"
flag() { smoke_flag_value "$1" "$flags_file" || true; }
default_game=$(smoke_flag_value game "$kit/game.txt" || true)
compile_cc() (
    compile_flags=$1
    shift
    smoke_build "$kit" "$default_game" "$compile_flags" '' "$zig" c++ "$@"
)
link_cc() (
    link_game=$1
    shift
    smoke_build "$kit" "${link_game:-$default_game}" "$ldflags" "$libs" "$zig" c++ "$@"
)

cxxflags=$(flag cxxflags)
native=$(flag native)
ldflags=$(flag ldflags)
libs=$(flag libs)
[ -n "$cxxflags" ] && [ -n "$libs" ] || fail "build-flags.txt has no cxxflags or libs"
[ -n "$native" ] || fail "build-flags.txt has no native line"
# The target named, for compiling and linking: not this system's own, whatever it is (kit.cmake).
for f in "$cxxflags" "$ldflags"; do
    case $f in *"-target $(uname -m)-linux-gnu.$floor "*) ;; *) fail "build-flags.txt doesn't name the target (glibc $floor): $f" ;; esac
done
echo "native: $native"

cat > "$scratch/hello.cpp" <<'EOF'
#include <atomic>
#include <cstdio>
#include <expected>
#include <string>
#include <thread>
#include <vector>
static std::expected<int, std::string> half(int n) {
    if (n % 2) return std::unexpected(std::string("odd"));
    return n / 2;
}
int main() {
#if defined(__aarch64__) && defined(__ARM_FEATURE_SVE)
    // The compiler's target as the build-flags give it, used even where this
    // small program's loops aren't vectorised: SVE must not reach an ARM64
    // player whose processor or kernel lacks it (the baseline check below).
    asm volatile("cntb x9" ::: "x9");
#endif
    std::vector<std::thread> pool;
    std::atomic<int> sum{0};
    for (int i = 0; i < 4; ++i) pool.emplace_back([&sum, i] { sum += i; });
    for (auto& t : pool) t.join();
    const auto h = half(84);
    std::printf("hello %d %s\n", h ? *h + sum.load() : -1, half(3) ? "?" : half(3).error().c_str());
    return 0;
}
EOF
cd "$scratch"
# shellcheck disable=SC2086
compile_cc "$cxxflags $native" -c hello.cpp -o hello.o
# Without the kit's libs: they hold the game's own main (linked whole), which
# the stand-in game below links.
# shellcheck disable=SC2086
compile_cc "$ldflags" -o hello hello.o -lpthread
said=$(./hello) || fail "the compiled program failed (exit $?): $said"
[ "$said" = "hello 48 odd" ] || fail "the compiled program said: $said"
echo "compile, link and run: ok"

# The kit's library with empty function tables and the game key `qilin lift`
# writes (game_key.cpp, from its template: link_check.cpp defines no key, so
# this fails to link without it, as the player's build would). Started
# with no folder, the stand-in game stops at once with its usage (exit 2,
# tokyobus/src/main.cpp), having loaded everything it links.
# shellcheck disable=SC2086
compile_cc "$cxxflags $native" -c "$here/link_check.cpp" -o link_check.o
sed 's/@QILIN_GAME_KEY@/tbg1/' "$here/../../recomp/src/game_key.cpp.in" > game_key.cpp
# shellcheck disable=SC2086
compile_cc "$cxxflags $native" -c game_key.cpp -o game_key.o
# shellcheck disable=SC2086
link_cc '' -o "$exe" link_check.o game_key.o
set +e
"./$exe" > run.txt 2>&1
code=$?
set -e
[ "$code" -eq 2 ] && grep -q '^usage: ' run.txt || { cat run.txt; fail "the stand-in game ended with $code, not its usage"; }
# SDL3 is built without a word when libusb's headers aren't there, and then reads no Switch 2 controller.
grep -aq 'libusb-1\.0\.so' "$exe" || fail "SDL3 in $exe was built without libusb (Switch 2 controllers)"
echo "kit link: ok ($(du -h "$exe" | cut -f1))"

if [ "${QILIN_ARM64_BASELINE_TEST:-0}" = 1 ]; then
    command -v qemu-aarch64 > /dev/null || fail "the ARM64 baseline check needs qemu-aarch64 (qemu-user)"
    # A negative control: the emulated processor really refuses SVE (running
    # on a newer ARM build runner alone proves nothing).
    cat > sve-control.cpp <<'EOF'
int main() { asm volatile("cntb x9" ::: "x9"); return 0; }
EOF
    # shellcheck disable=SC2086
    compile_cc "$cxxflags" -mcpu=cortex_x3 -c sve-control.cpp -o sve-control.o
    # shellcheck disable=SC2086
    compile_cc "$ldflags" -o sve-control sve-control.o
    set +e
    (ulimit -c 0; qemu-aarch64 -cpu cortex-a53 ./sve-control) > sve-control.txt 2>&1
    code=$?
    set -e
    [ "$code" -eq 132 ] || { cat sve-control.txt; fail "the SVE control ended with $code under QEMU's Cortex-A53, not SIGILL (132)"; }
    echo "baseline ARM64: QEMU's Cortex-A53 refuses SVE"
    said=$(qemu-aarch64 -cpu cortex-a53 ./hello) || fail "the compiled program doesn't run on a baseline ARM64 processor"
    [ "$said" = "hello 48 odd" ] || fail "the compiled program said on a baseline ARM64 processor: $said"
    set +e
    qemu-aarch64 -cpu cortex-a53 "./$exe" > baseline-run.txt 2>&1
    code=$?
    set -e
    [ "$code" -eq 2 ] && grep -q '^usage: ' baseline-run.txt || { cat baseline-run.txt; fail "on a baseline ARM64 processor the stand-in game ended with $code, not its usage"; }
    echo "baseline ARM64: the compiled program and the linked kit run without SVE or LSE"
fi

# The launcher starts, inside a frontend's AppImage too, and says what it can do (no window).
"$top/Play $title" --help | grep -q -e '--setup' || fail "the launcher doesn't start"
APPDIR=/tmp/.mount_smoke LD_LIBRARY_PATH=/tmp/.mount_smoke/usr/lib "$top/Play $title" --help | grep -q -e '--setup' ||
    fail "the launcher doesn't start from an AppImage"
echo "launcher: starts"

# The recompiler starts and answers the launcher's identify contract: JSON
# on standard output, exit 2 for what isn't a game folder (a file, an empty
# folder).
"$kit/qilin" --version
printf '\011\000' > standin.bin
mkdir "empty folder"
for input in standin.bin "empty folder"; do
    set +e
    "$kit/qilin" identify "$input" --json > identify.json 2> identify.log
    code=$?
    set -e
    [ "$code" -eq 2 ] && grep -q '"ok": false' identify.json || { cat identify.json identify.log; fail "qilin identify said $code for $input"; }
done
echo "recompiler: ok"

# Nothing newer than the oldest glibc, and only the system's own libraries.
for f in "$top/Play $title" "$kit/qilin" "$scratch/$exe"; do
    # Each tool's own failure stops the test: piped, an unreadable program would pass as needing nothing.
    symbols=$(objdump -T "$f") || fail "objdump can't read $(basename "$f")"
    newest=$(printf '%s\n' "$symbols" | grep -o 'GLIBC_[0-9][0-9.]*' | sed 's/GLIBC_//' | sort -uV | tail -1)
    [ -n "$newest" ] || fail "$(basename "$f") names no glibc version"
    dynamic=$(readelf -d "$f") || fail "readelf can't read $(basename "$f")"
    [ "$(printf '%s\n%s\n' "$newest" "$floor" | sort -V | tail -1)" = "$floor" ] || fail "$(basename "$f") needs glibc $newest (newer than $floor)"
    needed=$(printf '%s\n' "$dynamic" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | tr '\n' ' ')
    for n in $needed; do
        case $n in
        libc.so.*|libm.so.*|libdl.so.*|libpthread.so.*|librt.so.*|ld-linux*.so.*) ;;
        *) fail "$(basename "$f") needs $n from the system" ;;
        esac
    done
    echo "$(basename "$f"): glibc $newest at most; needs $needed"
done
echo "smoke test: passed"
