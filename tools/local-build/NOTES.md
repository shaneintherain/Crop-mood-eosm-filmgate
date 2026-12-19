# Building FilmGate locally with clang (emulator testing only)

These builds are for the emulator only. Builds for the real camera still come from GitHub's GCC 5.4 build.

## What this uses

- clang 18 with `--target=armv5te-none-eabi -mcpu=arm946e-s -mfloat-abi=soft`.
- ld.lld, llvm-objcopy and the other llvm-* tools, wrapped as `arm-none-eabi-*` in `bin/`.
- newlib headers: sparse checkout of `newlib/libc/include` from github.com/mirror/newlib-cygwin. A minimal `newlib.h` goes in `extra_inc/`.
- libgcc replacement: compiler-rt builtins, from a sparse checkout of `compiler-rt/lib/builtins` in github.com/llvm/llvm-project.
  - Compile all generic `*.c`, plus `arm/aeabi_*`, for armv5te soft-float.
  - Add `rtobj_memset.c`.
  - Archive the result as `libgcc/libgcc.a`. The gcc wrapper reports it for `-print-libgcc-file-name`.
- Python 2 helpers:
  - `bin/py2shim` is passed as `PYTHON=`.
  - `clang_fixes.py` also converts `modules/checkdep.py` to Python 3.

## Local-only source tweaks

`clang_fixes.py` makes these changes in a scratch copy. They are never committed.

1. Remove `naked` from `backtrace_getstr` and `copy_and_restart`. They contain C code, which GCC tolerates and clang refuses.
2. Change `%%lr`, `%%sp` and `%%pc` to `lr`, `sp` and `pc` in `arm-mcr.h`.
3. Move the nested function `busy_vsync` in zebra.c to file scope. Nested functions are a GCC extension.
4. Mark `reverse_bytes_order` (chdk-dng.c) and `mem_perf_asm_128` (bench) `noinline`. Their inline asm uses fixed labels.
5. Add module_strings placeholders, as the GitHub workflow does.
6. Convert `checkdep.py` to Python 3.

## Wrapper flags

### Compiler (gcc wrapper)

| Flag | Why |
|---|---|
| `-fcommon` | GCC 5 default |
| `-fno-builtin-printf -fno-builtin-strchr` | No calls to `putchar`/`memchr`, which the build doesn't provide |
| `-fno-unwind-tables -fno-asynchronous-unwind-tables -fno-exceptions -fno-addrsig` | No extra sections in modules |
| `-O0` for `tcc/` | Optional safety |

The wrapper drops `-fshort-double`, which clang does not support.

### Linker (ld wrapper)

- `-b binary` needs `-m armelf`.
- The core link (`-o magiclantern`) adds `--undefined-glob=__aeabi_*`, so every helper the modules may need is in the core.
- Each `.mo` gets `.ARM.exidx*`, `.rel.ARM.exidx*`, `.note.GNU-stack` and `.llvm_addrsig` stripped. The module loader (TinyCC) crashes on `.ARM.exidx` sections and their `R_ARM_PREL31` relocations.

## Build

```sh
PATH=<kit>/bin:$PATH
make -C platform/EOSM.202 zip SHELL=/bin/bash PYTHON=<kit>/bin/py2shim -j2
```

About one minute for a full build.

## Known difference from the GitHub build

GCC 5 builds with `-fshort-double`, so `double` is 32-bit. clang's `double` is 64-bit. Floating-point edge cases can therefore differ. Seen so far: Exposure > Shutter with 0 fps shows "N/A" on GCC and "0.0" on clang. Anything involving float maths must be confirmed on a GitHub build.
