#!/bin/bash
# build.sh: builds the whole program out of its sources into build/. What it takes from other projects is fetched once into third/, each at a fixed version (LICENSES.md).
# JOBS=N: how many compilers at once.
set -e; cd "$(dirname "$(realpath "$0")")"; J=${JOBS:-$(nproc)}; say() { printf '\n== %s\n' "$*"; }
miss=(); for t in git cmake ninja g++ clang clang++ ld64.lld cargo python3 pkg-config curl strip; do command -v $t > /dev/null || miss+=("$t"); done
for l in fuse3 libcurl openssl zlib Qt6Quick; do pkg-config --exists $l 2>/dev/null || miss+=("$l (its development files)"); done
[ ${#miss[@]} = 0 ] || { printf 'build.sh: missing: %s\n' "${miss[@]}"; echo "Arch:   sudo pacman -S --needed base-devel git cmake ninja clang lld llvm rustup python fuse3 curl boost lzfse qt6-declarative passt btrfs-progs"; exit 1; }
again() { for i in 1 2 3 4; do "$@" && return; [ $i = 4 ] || { echo "again in $((i * 5)) s"; sleep $((i * 5)); }; done; return 1; }
take() {                                                                     # NAME ADDRESS COMMIT [SUBMODULE...]
    local d=$1 u=$2 c=$3; shift 3; [ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" = "$c" ] && [ -e "$d/.git" ] && return
    say "Fetching ${d##*/}"; mkdir -p "$d"; [ -e "$d/.git" ] || git -C "$d" init -q; again git -C "$d" fetch -q --depth 1 "$u" "$c"; git -C "$d" checkout -q -f "$c"; [ $# = 0 ] || again git -C "$d" submodule update -q --init --depth 1 "$@"; }
mkdir -p build/lib third
# dynarmic translates the phone's ARM code; dynarmic.patch is ours
take dynarmic https://github.com/x86sim/dynarmic.git c247e6256abccf603f38ee8c147976b8f0a92260 externals/{fmt,mcl,robin-map,xbyak,zycore,zydis,oaknut,biscuit}
K=$(sha256sum < dynarmic.patch | cut -c1-64); if [ "$(cat dynarmic/.git/patched 2>/dev/null)" != "$K" ]; then               # the patch is new or another: from the clean version on (what was changed there by hand is kept in build/)
    say "dynarmic with our changes"; git -C dynarmic diff > build/dynarmic-before.patch; git -C dynarmic checkout -q -f HEAD -- .; git -C dynarmic apply ../dynarmic.patch; echo "$K" > dynarmic/.git/patched; fi
if [ ! -e third/boost/usr/include/boost/version.hpp ]; then mkdir -p third/boost/usr/include
    if [ -e /usr/include/boost/icl/interval_set.hpp ]; then ln -sfn /usr/include/boost third/boost/usr/include/boost
    else say "Fetching boost's headers"; curl -fsSL --retry 3 -o third/boost.tgz https://archives.boost.io/release/1.92.0/source/boost_1_92_0.tar.gz; echo "c4a3b310ddd2472416e091067166b0713be97c63f38c212c484ada022fd296ce *third/boost.tgz" | sha256sum -c --quiet -; tar xzf third/boost.tgz -C third/boost/usr/include --strip-components=1 boost_1_92_0/boost; rm third/boost.tgz; fi; fi
# the GPU library, and metal2vulkan in the folder beside it
take third/reims-vgpu https://github.com/YahiaAngelo/reims-vgpu.git 7d9718ab261e405991b828ff91b943183960f4c1; take third/metal2vulkan https://github.com/YahiaAngelo/metal2vulkan.git 2d97c7519965e9dd945595bd9291d570d4903b6d
G="$(git -C third/reims-vgpu rev-parse HEAD) $(sha256sum < reims-vgpu.patch | cut -c1-64)"; if [ "$(cat third/reims-vgpu/.git/patched 2>/dev/null)" != "$G" ]; then       # reims-vgpu.patch is ours, as with dynarmic
    git -C third/reims-vgpu diff > build/reims-vgpu-before.patch; git -C third/reims-vgpu checkout -q -f HEAD -- .; git -C third/reims-vgpu apply ../../reims-vgpu.patch; echo "$G" > third/reims-vgpu/.git/patched; fi
say "The engine"; [ -e build/build.ninja ] || cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Release . > build/cmake.out || { tail -20 build/cmake.out; exit 1; }
ninja -C build -j"$J" iosrun; tools/view/build.sh
say "The app"; app/build.sh
if [ ! -e build/lib/libreims_vgpu_c.so ] || [ "$(cat build/lib/made-from 2>/dev/null)" != "$G" ]; then say "The GPU library (some minutes)"
    (cd third/reims-vgpu && cargo build --release -j "$J" -p reims-vgpu-c); strip -o build/lib/new.so "${CARGO_TARGET_DIR:-third/reims-vgpu/target}/release/libreims_vgpu_c.so"; mv build/lib/new.so build/lib/libreims_vgpu_c.so; echo "$G" > build/lib/made-from; fi
ln -sfn libreims_vgpu_c.so build/lib/libreims_vgpu.so
say "The readers of Apple's images"
# lzfse comes with apfs-fuse, whose reader of Apple's disks is a program of its own (GPL 2)
take third/apfs-fuse https://github.com/sgan81/apfs-fuse.git 66b86bd525e8cb90f9012543be89b1f092b75cf3 3rdparty/lzfse
if [ ! -x build/apfsfuse ]; then grep -q '<cstdint>' third/apfs-fuse/ApfsLib/PList.h || sed -i '3i #include <cstdint>' third/apfs-fuse/ApfsLib/PList.h
    F=$(pkg-config --cflags fuse3); cmake -G Ninja -S third/apfs-fuse -B build/apfs -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_C_FLAGS="$F" -DCMAKE_CXX_FLAGS="$F -w" > build/apfs.out 2>&1 || { tail -20 build/apfs.out; exit 1; }
    ninja -C build/apfs -j"$J" apfs-fuse lzfse; cp build/apfs/apfs-fuse build/apfsfuse; fi
if [ ! build/aeafs -nt firmware/aeafs.cpp ]; then L=third/apfs-fuse/3rdparty/lzfse/src
    [ -e build/apfs/liblzfse.a ] || { for f in "$L"/lz*.c; do gcc -O2 -c "$f" -o "build/$(basename "$f" .c).lz.o"; done; mkdir -p build/apfs; ar rcs build/apfs/liblzfse.a build/*.lz.o; rm -f build/*.lz.o; }
    g++ -O2 -std=c++20 -w -I"$L" -o build/aeafs firmware/aeafs.cpp $(pkg-config ${OLD:+--static} --cflags --libs fuse3 libcurl openssl zlib) build/apfs/liblzfse.a; fi
P=firmware/shaders/libAppleParavirtCompilerPluginIOGPUFamily.dylib; [ $P -nt firmware/shaders/plugin.c ] || firmware/shaders/build.sh $P
say "Built. ./ios app opens it, ./package.sh packs it, ./install.sh installs it"
