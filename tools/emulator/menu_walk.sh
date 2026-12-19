#!/bin/sh
# usage: menu_walk.sh OUTDIR CARD [extra drive.py steps...]
# Boots the virtual EOS M to Live View in movie mode, sets Canon's display-on flag,
# opens the FilmGate menu, then runs any extra steps.
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1; CARD=$2; shift 2
rm -f "$CARD/ML/modules/loading.lck"
exec timeout 600 python3 "$HERE/drive.py" "$OUT" "$CARD" wait:45 key:v wait:6 key:p wait:4 key:p wait:10 dispon:x wait:2 key:m wait:4 "$@"
