# FilmGate virtual EOS M: setup notes

How the virtual EOS M was built on 2026-12-18. The emulator is Magic Lantern's QEMU fork.

**Private files.** Keep ROM0.BIN, ROM1.BIN and SFDATA.BIN private. They never go into the FilmGate repo.

## What you need

- ROM0.BIN and ROM1.BIN, from ML/LOGS on the camera's card.
- SFDATA.BIN, from the `tool-sf-dump` build. That build writes the file to ML/LOGS once, at start-up.
- A FilmGate build zip.

## Build the emulator

1. Clone the `qemu-eos-v4.2.1` branch of github.com/reticulatedpines/qemu-eos.
2. Fetch the two submodules from their GitHub mirrors, at the commits pinned in the tree:
   - `ui/keycodemapdb` from github.com/qemu/keycodemapdb, commit 6b3d716
   - `dtc` from github.com/qemu/dtc, commit 88f1890
3. Run configure, outside the source folder:
   `--target-list=arm-softmmu --enable-plugins --disable-docs --enable-vnc --disable-gtk --disable-sdl --disable-vte --disable-werror --disable-git-update --disable-capstone --disable-slirp --disable-tools`
4. Build: `make -j2 GIT_SUBMODULES=`
5. Build the plugin: `make plugins GIT_SUBMODULES=`
6. Copy `tests/plugin/libmagiclantern.so` to `arm-softmmu/plugins/`.

## Source changes for the EOS M

- **block/vvfat.c.** Write `BOOTDISK` at offset 0x40 of the generated boot sector. Together with the drive option `file.label=EOS_DEVELOP`, this makes a folder act as a bootable Magic Lantern card.
- **hw/eos/mpu_spells/EOSM.h.** In the "Mode group" reply (#1.1), change bytes 4 and 5 from 0x02 to 0x14. The camera then starts in movie mode.

## ROM copy patches

These come from the emulator's own `cam_config/EOSM/patches.gdb`. They are applied to a working copy of ROM1. File offset = address & 0xFFFFFF.

| Address | New value | Purpose |
|---|---|---|
| 0xFF1BE4AC | 0xE3A00015 | Stop the "DL ERROR" loop |
| 0xFF3460C4 | 0xE3A00001 | localI2C_Write always succeeds |
| 0xFF3460C8 | 0xE12FFF1E | (return from localI2C_Write) |

## Virtual card

1. Unzip the build into a folder.
2. Put ROM0.BIN and the **unpatched** ROM1.BIN in `ML/LOGS`. FilmGate then skips its 32 MB backup, which is very slow in the emulator.
3. Delete `ML/modules/loading.lck` before every run. The virtual card does not pass file deletions back to the folder, so the leftover lock would turn module autoload off.

**Caution.** The virtual card scrambles files that FilmGate writes, such as logs. Read FilmGate's state from memory instead: use the monitor command `xp`, with addresses from `ML/modules/EOSM_202.sym`.

## Run

- Environment: `QEMU_EOS_WORKDIR=<folder containing EOSM/ROM0.BIN ROM1.BIN SFDATA.BIN>`
- Command: `qemu-system-arm -M EOSM,firmware=boot=1 -display none` plus:
  - `-drive if=sd,format=raw,file=fat:rw:<card>,file.label=EOS_DEVELOP`
  - `-drive if=ide,format=raw,file=fat:rw:<empty folder>`
  - a monitor socket, and `-gdb tcp::1234`
- FilmGate debug messages: add `-plugin .../libmagiclantern.so,arg=debugmsg_addr=0x40d4 -d debugmsg`.

## Getting to the FilmGate menu

1. Wait about 45 s.
2. Press `v`, the emulator's movie-mode key. FilmGate checks "LV movie select", and this key sets it to 2.
3. Press `p` twice. A round trip through playback makes Canon set up the screen in Live View.
4. Set Canon's display-on flag. It is the word at `*(0x3E758) + 0x1C`. Write 1 there through the gdb stub. The address changes on every boot, so read the pointer first. Without this flag, FilmGate closes its menu straight away, because the emulator never switches on the Live View display.
5. Press `m` (MENU). The FilmGate menu opens, and the arrow keys navigate it.

The keys are `drive.py` steps: `wait:S`, `key:NAME`, `shot:NAME`, `dispon:x`. `gdbpoke.py` is a 40-line GDB remote client.

## Scripts

These scripts are in the same folder as this file.

### drive.py

Takes a list of steps:

- `wait:S`: wait S seconds.
- `key:NAME`: press a key. Gap between presses: environment `KEYGAP`, default 1.2 s. Shorter gaps drop presses.
- `shot:NAME`: take a screenshot.
- `dispon:x`: set Canon's display-on flag.
- `tab:Expo|Overlay|Movie|Settings`: open a menu tab by setting the menu's `selected` flag in memory. The D-pad has no tab-strip focus (see below), and the emulator has no touch.

### menu_walk.sh

Usage: `menu_walk.sh OUT CARD [steps]`. Boots, enters movie mode, sets the display flag, opens the FilmGate menu, then runs any extra steps.

### menu_tour.sh

Usage: `menu_tour.sh OUT CARD`. Captures every menu page (9 screens) and builds one overview image, `OUT/tour.png`. About 2.5 minutes per run.

### gdbpoke.py

A minimal GDB remote client: halt, read and write memory, continue. It also has `select_menu`.

## Keys

| Key | Button |
|---|---|
| Arrows | D-pad |
| `[` `]` | Main dial |
| `spc` | SET |
| `m` | MENU |
| `p` | PLAY |
| `i` | INFO |
| `q` | Q |
| `l` | LV |
| `z` / `x` | Zoom |
| Shift | Half-shutter |
| `v` | Movie mode |
| `f10` | Power switch |

Pressing `f10` shuts the camera down cleanly. FilmGate saves its `.cfg` files, so settings can be checked across a power cycle.

## Memory addresses for build 2026-12-17

Look these up again in `ML/modules/EOSM_202.sym` after code changes.

| Address | What |
|---|---|
| 0x114010 | `ml_started` |
| 0x11c8d8 | `lv` |
| 0x1293b4 | `lv_movie_select`. Must be 2 for FilmGate's movie checks. The `v` key sets it. |
| 0x1293fc | `shooting_mode` |
| 0x119578 | Menu shown flag |
| 0x119574 | Menu list root |
| `*(0x3E758) + 0x1C` | Canon display-on flag |

## Findings so far

- **Tab strip is not reachable with the D-pad.** The menu.c comment says Up from the first row focuses the tab strip, but `slim_tab_focus` is never set to 1. Tabs change by touch only.
- **Movie, Recorded Size:** "15.9 ms" runs to the right screen edge.
- **Settings, Clip Names:** "Date (M01-1234)" and its arrow go past the right edge of the selection bar.

## Limits

- No image sensor: no Live View picture, no recording, no crop-mode timing.
- FilmGate's shooting-screen overlay is not drawn. All `get_global_draw()` conditions read OK. The overlays are redrawn on Live View's frame timing, which the emulator never produces.
- No HDMI, audio or timecode, no touch input, no card-speed testing.
