#!/bin/sh
# One-time setup for local clang builds of FilmGate (emulator testing only; camera builds come from GitHub).
# Needs: clang, ld.lld, llvm-objcopy/ar/nm/readelf/strip/ranlib/objdump/size (LLVM 18 tested), git, python3.
# usage: setup_local_build.sh [FG_LBUILD folder, default /home/claude/lbuild]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
LB=${1:-${FG_LBUILD:-/home/claude/lbuild}}
mkdir -p "$LB/bin" "$LB/extra_inc" "$LB/libgcc" "$LB/rtobj" && cd "$LB"
# newlib C headers (GCC's ARM toolchain ships these)
[ -d newlib ] || { git clone -q --depth 1 --filter=blob:none --sparse https://github.com/mirror/newlib-cygwin newlib
                   (cd newlib && git sparse-checkout set newlib/libc/include newlib/libc/machine/arm); }
printf '#ifndef __NEWLIB_H__\n#define __NEWLIB_H__ 1\n#include <_newlib_version.h>\n#define _WANT_IO_C99_FORMATS 1\n#define _MB_LEN_MAX 1\n#endif\n' > extra_inc/newlib.h
# libgcc replacement from LLVM compiler-rt builtins
[ -d llvm ] || { git clone -q --depth 1 --filter=blob:none --sparse https://github.com/llvm/llvm-project llvm
                 (cd llvm && git sparse-checkout set compiler-rt/lib/builtins); }
B=llvm/compiler-rt/lib/builtins
for f in $B/*.c $B/arm/aeabi_*.S $B/arm/aeabi_*.c "$HERE/rtobj_memset.c"; do
  n=$(echo "$f" | sed 's#.*/##; s#\.[cS]$#.o#')
  clang --target=armv5te-none-eabi -mcpu=arm946e-s -mfloat-abi=soft -O2 -ffreestanding -fno-builtin \
        -isystem newlib/newlib/libc/include -isystem extra_inc -I$B -c "$f" -o "rtobj/$n" 2>/dev/null || true
done
rm -f libgcc/libgcc.a; llvm-ar rcs libgcc/libgcc.a rtobj/*.o
# tool wrappers
cp "$HERE/bin/arm-none-eabi-gcc" "$HERE/bin/arm-none-eabi-ld" "$HERE/bin/py2shim" bin/
sed -i "s#\${FG_LBUILD:-/home/claude/lbuild}#$LB#g" bin/arm-none-eabi-gcc
cp bin/arm-none-eabi-gcc bin/arm-none-eabi-cc
for t in objcopy objdump ar ranlib readelf strip nm size; do printf '#!/bin/sh\nexec llvm-%s "$@"\n' $t > bin/arm-none-eabi-$t; done
chmod +x bin/*
echo "local build tools ready in $LB"
