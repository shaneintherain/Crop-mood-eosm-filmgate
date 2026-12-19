#!/bin/sh
# Build FilmGate with clang from a git checkout, in a scratch copy (the checkout itself is not touched).
# usage: build_local.sh REPO_DIR [ref, default HEAD] [FG_LBUILD folder]  -> prints the path of the zip
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$1" && pwd); REF=${2:-HEAD}; LB=${3:-${FG_LBUILD:-/home/claude/lbuild}}
SRC="$LB/src_copy"
rm -rf "$SRC"; git clone -q "$REPO" "$SRC"; (cd "$SRC" && git checkout -q "$REF")
# also bring over uncommitted changes from the checkout, so work in progress can be tested
(cd "$REPO" && git diff HEAD) | (cd "$SRC" && git apply --allow-empty 2>/dev/null || true)
# optional: one more patch (e.g. the emulator-only Live View stand-in), FG_EXTRA_PATCH=file
if [ -n "$FG_EXTRA_PATCH" ]; then (cd "$SRC" && git apply "$FG_EXTRA_PATCH"); fi
cd "$SRC" && python3 "$HERE/clang_fixes.py" . > /dev/null
PATH="$LB/bin:$PATH" make -C platform/EOSM.202 zip SHELL=/bin/bash PYTHON="$LB/bin/py2shim" -j"$(nproc)" > "$LB/build.log" 2>&1 \
  || { tail -20 "$LB/build.log"; exit 1; }
if grep -q "Will NOT load on" "$LB/build.log"; then grep -A2 "Will NOT load on" "$LB/build.log"; echo "WARNING: a module will not load"; fi
ls "$SRC"/platform/EOSM.202/magiclantern-*.zip
