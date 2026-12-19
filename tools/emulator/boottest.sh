#!/bin/sh
# usage: boottest.sh OUTDIR CARD   -> prints OK, or CRASH if the virtual camera hit a bad memory access
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1; CARD=$2
rm -f "$CARD/ML/modules/loading.lck"
timeout 200 python3 "$HERE/drive.py" "$OUT" "$CARD" wait:55 shot:boot > /dev/null 2>&1
if grep -a -q "MEMTX\|Assertion" "$OUT/qemu.log"; then echo CRASH; else echo OK; fi
