# Stand-in Live View for the virtual EOS M

The emulator does not emulate Canon's Live View picture pipeline. Without this stand-in, FilmGate's shooting screen never appears in the virtual camera.

This folder adds an **emulator-only** FilmGate build that supplies a picture itself, taken from one frame of an MLV clip. With it, the virtual camera shows FilmGate's shooting screen for every format, with the clip's picture behind it:

- the top bar (audio meters, temperature, FPS, card space)
- the bottom bar (format, frame, bit depth, aperture, shutter, ISO, white balance, battery)
- the frame outline and the black bars beside narrow frames

**Never put this build on a camera.** It replaces parts of FilmGate that the camera needs:

- the raw copy from the sensor
- the H.264 bitrate task
- the standby compression test

## What the patch changes

All changes are in `ml-emulator-live-view.patch`.

- **`src/state-object.c`** (the stand-in). A task runs about 24 times a second:
  - it puts `ML/EMU/LV.UYV` into Canon's three Live View picture buffers and points the display at them;
  - it writes Canon's sensor-size and frame-timing registers through Canon's own register writer, so crop_rec's hook puts in the selected format's values, as on the camera;
  - it calls FilmGate's per-frame hook and the display frame signal.

  Its priority is 0x13, above Magic Lantern's tasks, like Canon's Evf task on the camera.
- **`src/raw.c`.** The raw frame comes from `ML/EMU/RAW16.BIN`. It is scaled to the size the selected format reads (2x2 Bayer cells kept), packed to 14 bits and put into the raw buffer. It is packed again only when the size changes.
- **`src/bitrate.c`.** `bitrate_task` (H.264 only) is not started. The EOS M has a fixed number of task slots, and the stand-in needs one. Taking an extra slot left the compression task without one, and the recording module never started.
- **`modules/mlv_lite/mlv_lite.c`.** The standby compression test is off, because Canon's lossless encoder is not emulated. In the emulator, the test's copy kept restarting until the firmware stopped with "Illegal interrupt 0xCA".

## Build tools

1. **mlvframe** pulls one frame out of an MLV clip. It uses MLV App's LJ92 decoder, from `src/mlv/liblj92/` in github.com/ilia3101/MLV-App. Build it next to these scripts:

   ```
   gcc -O2 -I<MLV-App>/src/mlv/liblj92 mlvframe.c <MLV-App>/src/mlv/liblj92/lj92.c -o mlvframe
   ```

2. **The stand-in picture** (any frame number; the last number brightens the screen picture):

   ```
   python3 makefeed.py CLIP.MLV 10 feed 2.2
   ```

3. **The emulator-only build.** This uses the local build kit. The checkout itself is not changed.

   ```
   FG_EXTRA_PATCH=$PWD/ml-emulator-live-view.patch sh ../../local-build/build_local.sh <repo>
   ```

4. **The virtual card:**

   ```
   sh live_view_card.sh <zip from step 3> feed card_lv
   ```

## Run

```
sh live_view_run.sh out card_lv wait:10 shot:screen
sh live_view_run.sh tour card_lv $(python3 format_tour.py)     # every format and frame, about 25 minutes
```

`live_view_run.sh` boots the virtual camera and goes to the shooting screen. It sends movie mode, PLAY twice, the display-on flag, and a half-press that closes Canon's mode guide. Then it runs your steps.

Each run starts from default settings. Set `KEEP_SETTINGS=1` to keep the card's `.cfg` files.

## What it can and cannot show

**Correct**
- FilmGate's bars, frame outlines and side bars for each format and frame
- the menus over Live View
- the frame rate from the format's sensor timing
- the recorded size

**Not real**
- **Canon's x5 zoom box and arrows.** They show in the formats that run in x5 (most 3x3 crops). In the emulator, Canon and FilmGate draw into the same screen layer. On the camera, FilmGate keeps them hidden.
- **The picture.** It is the same still frame for every format. On the camera, the preview shows the format's own crop.
- **Exposure readouts.** ISO 0 and a shutter angle taken from frame timing, because the virtual lens and sensor give no exposure data.
- **Not emulated at all:** recording, audio, timecode input and HDMI.

## drive.py steps added for this work

- `peek:sym,0xaddr,...`: read memory words.
- `regs:N`: processor registers.
- `sample:N`: which DryOS task is running.
- `stack:N`: the stack, with any strings it points to.

Environment variable `QEMU_D` overrides the emulator's `-d` flags when `DEBUGMSG` is set.
