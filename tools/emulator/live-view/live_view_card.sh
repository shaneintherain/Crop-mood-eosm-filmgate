#!/bin/sh
# Virtual card for the emulator-only build: make_card.sh plus the stand-in picture.
# usage: live_view_card.sh BUILD.zip FEED_DIR CARD_DIR [FG_EMU folder]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ZIP=$1; FEED=$2; CARD=$3
sh "$HERE/../make_card.sh" "$ZIP" "$CARD" ${4:-}
mkdir -p "$CARD/ML/EMU"
cp "$FEED/LV.UYV" "$FEED/RAW16.BIN" "$CARD/ML/EMU/"
echo "stand-in picture: $FEED"
