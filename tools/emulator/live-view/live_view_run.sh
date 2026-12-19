#!/bin/sh
# Boot a live-view card to FilmGate's shooting screen, then run more drive.py steps.
# usage: live_view_run.sh OUTDIR CARD_DIR [steps...]   (KEEP_SETTINGS=1 keeps the card's .cfg files)
# Steps before yours: boot (45 s), movie mode (v), PLAY twice (Canon then sets up the screen),
# display-on flag, half-press (closes Canon's mode guide).
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$1; CARD=$2; shift 2
rm -f "$CARD/ML/modules/loading.lck"
[ -n "$KEEP_SETTINGS" ] || rm -f "$CARD"/ML/settings/*.cfg
exec python3 "$HERE/../drive.py" "$OUT" "$CARD" wait:45 key:v wait:3 key:p wait:3 key:p wait:4 dispon:x wait:3 key:shift wait:3 "$@"
