# FilmGate test tools (not part of the camera build)

These tools exist for development only. Nothing here goes onto the camera or into a release.

1. **Virtual EOS M (`emulator/`).** Magic Lantern's QEMU, patched for the EOS M. It runs Canon's firmware with FilmGate on a virtual SD card.
   - It can check that a build starts, walk every FilmGate menu page, change settings, and power-cycle.
   - It has no image sensor. A stand-in picture from an MLV clip can be fed in (see below); recording, HDMI and audio are not emulated.
2. **Local builds (`local-build/`).** These build FilmGate with clang instead of GitHub's GCC 5.4, so changes can be tried in the emulator within minutes.
   - Floating-point edge cases can differ from the GCC build. Camera builds always come from GitHub.

## Private files: never commit these

- ROM0.BIN, ROM1.BIN and SFDATA.BIN, copied from your own camera's card.
- SFDATA.BIN comes from the `tool-sf-dump` build, which writes it to ML/LOGS once.
- These files contain Canon firmware and camera-specific data. Keep them outside the repo.

## Quick start (fresh Linux session, about 10 minutes)

```sh
T=<this repo>/tools

# 1. Build the emulator (about 5 minutes)
$T/emulator/setup_emulator.sh /home/claude/emu

# 2. Put your private files in place. This also creates a patched ROM1 working copy.
$T/emulator/prepare_roms.py ROM0.BIN ROM1.BIN SFDATA.BIN /home/claude/emu

# 3. Set up local builds (once), then build the current checkout
$T/local-build/setup_local_build.sh /home/claude/lbuild
ZIP=$($T/local-build/build_local.sh <repo> HEAD /home/claude/lbuild | tail -1)
#    or use a build zip from GitHub Actions instead

# 4. Make a virtual card, then test
$T/emulator/make_card.sh "$ZIP" /home/claude/emu/card
FG_EMU=/home/claude/emu $T/emulator/boottest.sh /tmp/bt /home/claude/emu/card             # OK / CRASH
FG_EMU=/home/claude/emu $T/emulator/menu_tour.sh /tmp/tour /home/claude/emu/card           # /tmp/tour/tour.png
```

## Shooting screen with a picture (`emulator/live-view/`)

An emulator-only build shows FilmGate's shooting screen with one frame of an MLV clip as the stand-in Live View. `format_tour.py` captures every format and frame. Steps and limits are in `emulator/live-view/README.md`. **Never put that build on a camera.**

## More detail

- `emulator/NOTES.md`: how it works, keys, memory addresses, known limits and findings.
- `local-build/NOTES.md`: why each compiler flag and source tweak is needed.
