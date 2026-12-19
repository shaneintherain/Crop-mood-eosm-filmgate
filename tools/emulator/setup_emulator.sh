#!/bin/sh
# Builds Magic Lantern's QEMU (qemu-eos-v4.2.1) with the FilmGate EOS M patches.
# usage: setup_emulator.sh [FG_EMU folder, default /home/claude/emu]     (about 5 minutes on 2 cores)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
EMU=${1:-${FG_EMU:-/home/claude/emu}}
mkdir -p "$EMU" && cd "$EMU"
[ -d qemu-eos ] || git clone -q --depth 1 -b qemu-eos-v4.2.1 https://github.com/reticulatedpines/qemu-eos qemu-eos
cd qemu-eos
# the two submodules the ARM build needs, from GitHub mirrors (git.qemu.org is not reachable)
for pair in "ui/keycodemapdb qemu/keycodemapdb 6b3d716e2b6472eb7189d3220552280ef3d832ce" \
            "dtc qemu/dtc 88f18909db731a627456f26d779445f84e449536"; do
  set -- $pair
  if [ ! -f "$1/.fg_ok" ]; then
    rm -rf "$1"; git init -q "$1"
    (cd "$1" && git remote add origin "https://github.com/$2" && git fetch -q --depth 1 origin "$3" && git checkout -q FETCH_HEAD && touch .fg_ok)
  fi
done
for p in "$HERE"/qemu-patches/0[12]-*.patch; do git apply --check "$p" 2>/dev/null && git apply "$p" && echo "applied $(basename $p)"; done
mkdir -p ../qemu-eos-build && cd ../qemu-eos-build
../qemu-eos/configure --target-list=arm-softmmu --enable-plugins --disable-docs --enable-vnc --disable-gtk \
  --disable-sdl --disable-vte --disable-werror --disable-git-update --disable-capstone --disable-slirp --disable-tools > configure.log
make -j"$(nproc)" GIT_SUBMODULES= > make.log 2>&1
make plugins GIT_SUBMODULES= > plugins.log 2>&1
mkdir -p arm-softmmu/plugins && cp tests/plugin/libmagiclantern.so arm-softmmu/plugins/
mkdir -p "$EMU/cf_empty"
echo "emulator ready: $EMU/qemu-eos-build/arm-softmmu/qemu-system-arm"
