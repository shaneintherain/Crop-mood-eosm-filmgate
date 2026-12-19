#!/usr/bin/env python3
"""One frame of an MLV clip -> the two pictures the stand-in Live View uses.
usage: makefeed.py CLIP.MLV FRAME OUTDIR [brightness, default 1.0]
  OUTDIR/LV.UYV     720x480 screen picture (Canon's UYVY, signed colour), 16:9 in rows 37..443
  OUTDIR/RAW16.BIN  the raw Bayer values: width, height (uint32 LE), then uint16 LE values
  OUTDIR/LV.png     the screen picture, to look at
Needs ./mlvframe next to this script (build it: see README.md)."""
import os, subprocess, sys
import numpy as np
from PIL import Image

clip, frame, out = sys.argv[1], sys.argv[2], sys.argv[3]
gain = float(sys.argv[4]) if len(sys.argv) > 4 else 1.0
os.makedirs(out, exist_ok=True)
here = os.path.dirname(os.path.abspath(__file__))
pgm = os.path.join(out, 'sensor.pgm')
W, H, black, white, bpp = map(int, subprocess.check_output([os.path.join(here, 'mlvframe'), clip, frame, pgm]).split())

d = open(pgm, 'rb').read()
parts = d.split(b'\n', 3)
a = np.frombuffer(parts[3], dtype='>u2').reshape(H, W)
open(os.path.join(out, 'RAW16.BIN'), 'wb').write(np.array([W, H], '<u4').tobytes() + a.astype('<u2').tobytes())
os.remove(pgm)

# screen picture: half-size demosaic, rough daylight white balance, gamma
a = a.astype(np.float32)
r = a[0::2, 0::2]; g = (a[0::2, 1::2] + a[1::2, 0::2]) / 2; b = a[1::2, 1::2]
im = (np.stack([r, g, b], -1) - black) / (white - black) * gain * np.array([2.0, 1.0, 1.6])
im = np.clip(im, 0, 1) ** (1 / 2.2)
rgb = Image.fromarray((im * 255).astype(np.uint8)).resize((720, 443 - 37), Image.LANCZOS)
canvas = Image.new('RGB', (720, 480)); canvas.paste(rgb, (0, 37))
canvas.save(os.path.join(out, 'LV.png'))

c = np.asarray(canvas).astype(np.float32)
Y = 0.2126 * c[..., 0] + 0.7152 * c[..., 1] + 0.0722 * c[..., 2]
U = (c[..., 2] - Y) / 1.8556; V = (c[..., 0] - Y) / 1.5748
U = (U[:, 0::2] + U[:, 1::2]) / 2; V = (V[:, 0::2] + V[:, 1::2]) / 2
uyvy = np.zeros((480, 1440), np.uint8)
uyvy[:, 0::4] = np.clip(np.round(U), -128, 127).astype(np.int8).view(np.uint8)
uyvy[:, 1::4] = np.clip(Y[:, 0::2], 0, 255).astype(np.uint8)
uyvy[:, 2::4] = np.clip(np.round(V), -128, 127).astype(np.int8).view(np.uint8)
uyvy[:, 3::4] = np.clip(Y[:, 1::2], 0, 255).astype(np.uint8)
open(os.path.join(out, 'LV.UYV'), 'wb').write(uyvy.tobytes())
print('frame %s: %dx%d, black %d, white %d -> %s' % (frame, W, H, black, white, out))
