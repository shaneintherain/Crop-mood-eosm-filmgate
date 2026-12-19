#!/bin/sh
# Make a virtual SD card folder from a FilmGate build zip (the inner magiclantern-*.zip, or GitHub's outer zip).
# usage: make_card.sh BUILD.zip CARD_DIR [FG_EMU folder]
set -e
ZIP=$1; CARD=$2; EMU=${3:-${FG_EMU:-/home/claude/emu}}
rm -rf "$CARD"; mkdir -p "$CARD"
TMP=$(mktemp -d); unzip -q -o "$ZIP" -d "$TMP"
INNER=$(ls "$TMP"/magiclantern-*.zip 2>/dev/null | head -1)
if [ -n "$INNER" ]; then unzip -q -o "$INNER" -d "$CARD"; else cp -r "$TMP"/* "$CARD"/; fi
rm -rf "$TMP"
# FilmGate skips its slow 32 MB firmware backup when these are already on the card
mkdir -p "$CARD/ML/LOGS"
cp "$EMU/cams/EOSM/ROM0.BIN" "$CARD/ML/LOGS/ROM0.BIN"
cp "$EMU/cams/EOSM/ROM1.orig.BIN" "$CARD/ML/LOGS/ROM1.BIN"
echo "card ready: $CARD"
