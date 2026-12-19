#!/usr/bin/env python3
"""Put the camera's private files in place for the emulator. They NEVER go into the repo.
usage: prepare_roms.py ROM0.BIN ROM1.BIN SFDATA.BIN [FG_EMU folder]
Writes FG_EMU/cams/EOSM/{ROM0.BIN, ROM1.BIN (patched copy), ROM1.orig.BIN, SFDATA.BIN}.
The ROM1 patches are the emulator's own EOS M patches (cam_config/EOSM/patches.gdb)."""
import os, shutil, struct, sys
rom0, rom1, sf = sys.argv[1:4]
emu = sys.argv[4] if len(sys.argv) > 4 else os.environ.get('FG_EMU', '/home/claude/emu')
d = os.path.join(emu, 'cams', 'EOSM'); os.makedirs(d, exist_ok=True)
shutil.copy(rom0, os.path.join(d, 'ROM0.BIN'))
shutil.copy(rom1, os.path.join(d, 'ROM1.orig.BIN'))
shutil.copy(sf, os.path.join(d, 'SFDATA.BIN'))
data = bytearray(open(rom1, 'rb').read())
expect = {0xFF1BE4AC: 0xebfffec8, 0xFF3460C4: 0xe92d4038, 0xFF3460C8: 0xe59fc2a4}   # EOS M 2.0.2
patch  = {0xFF1BE4AC: 0xe3a00015, 0xFF3460C4: 0xe3a00001, 0xFF3460C8: 0xe12fff1e}   # no DL ERROR, localI2C_Write ok
for a, v in patch.items():
    o = a & 0xFFFFFF
    old = struct.unpack('<I', data[o:o+4])[0]
    if old != expect[a]: sys.exit('ROM1 at %x is %x, expected %x: not EOS M 2.0.2?' % (a, old, expect[a]))
    data[o:o+4] = struct.pack('<I', v)
open(os.path.join(d, 'ROM1.BIN'), 'wb').write(data)
print('ROMs ready in', d)
