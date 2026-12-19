#!/usr/bin/env python3
"""Boot the virtual EOS M, run a script of key presses and screenshots, then quit.

usage: drive.py OUTDIR CARD_DIR [--boot 0|1] STEP...
steps:  wait:SECONDS   key:QEMU_KEYNAME   shot:NAME
Keys (qemu-eos EOS M): arrows = up/down/left/right, spc = SET, m = MENU, p = PLAY,
i = INFO, q = Q, l = LiveView, bracketleft/bracketright = main dial, delete = trash.
"""
import os, socket, subprocess, sys, time
from PIL import Image

EMU = os.environ.get('FG_EMU', '/home/claude/emu')
out, card = sys.argv[1], sys.argv[2]
args = sys.argv[3:]
boot = '1'
if args[:1] == ['--boot']:
    boot, args = args[1], args[2:]
os.makedirs(out, exist_ok=True)
sock = '/tmp/qmon_drive.sock'
if os.path.exists(sock):
    os.remove(sock)
env = dict(os.environ, QEMU_EOS_WORKDIR=EMU + '/cams')
cmd = [EMU + '/qemu-eos-build/arm-softmmu/qemu-system-arm',
       '-drive', 'if=sd,format=raw,file=fat:rw:%s,file.label=EOS_DEVELOP' % card,
       '-drive', 'if=ide,format=raw,file=fat:rw:%s/cf_empty' % EMU,
       '-chardev', 'socket,server,nowait,path=%s,id=monsock' % sock,
       '-mon', 'chardev=monsock,mode=readline',
       '-name', 'EOSM', '-M', 'EOSM,firmware=boot=' + boot,
       '-display', 'none', '-serial', 'file:%s/serial.txt' % out, '-gdb', 'tcp::1234']
if os.environ.get('DEBUGMSG'):
    cmd += ['-plugin', EMU + '/qemu-eos-build/arm-softmmu/plugins/libmagiclantern.so,arg=debugmsg_addr=' + os.environ['DEBUGMSG'],
            '-d', os.environ.get('QEMU_D', 'debugmsg')]
log = open(out + '/qemu.log', 'w')
p = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT)
for _ in range(80):
    if os.path.exists(sock):
        break
    time.sleep(0.25)
s = socket.socket(socket.AF_UNIX)
s.connect(sock)
time.sleep(0.3)

def mon(line):
    s.send((line + '\n').encode())
    time.sleep(0.15)

for st in args:
    kind, _, val = st.partition(':')
    if kind == 'wait':
        time.sleep(float(val))
    elif kind == 'key':
        mon('sendkey ' + val)
        time.sleep(float(os.environ.get('KEYGAP', '1.2')))
    elif kind == 'dispon':
        sys.path.insert(0, EMU); import gdbpoke, re as _re
        mon('xp /1wx 0x3e758'); time.sleep(0.3)
        s.settimeout(1.0); raw = b''
        try:
            while True:
                d = s.recv(65536)
                if not d: break
                raw += d
        except Exception: pass
        base = int(_re.findall(r'0x[0-9a-f]{8}', raw.decode('latin1').split('0x0003e758',1)[-1])[0], 16)
        print('dispon', hex(base + 0x1c), gdbpoke.poke(1234, [(base + 0x1c, 1)]), flush=True)
    elif kind == 'tab':
        sys.path.insert(0, EMU); import gdbpoke
        sym = dict((l.split()[1], int(l.split()[0], 16)) for l in open(card + '/ML/modules/EOSM_202.sym') if len(l.split()) == 2)
        root = gdbpoke.menu_root_ptr(1234, sym['menu_get_root'])
        names, ok = gdbpoke.select_menu(1234, root, val)
        print('tab', val, ok, '' if ok else names, flush=True)
        time.sleep(1.0)
    elif kind == 'poke':
        sys.path.insert(0, EMU); import gdbpoke
        a, v = val.split(',')
        print('poke', val, gdbpoke.poke(1234, [(int(a, 16), int(v, 16))]), flush=True)
    elif kind == 'peek':
        sys.path.insert(0, EMU); import gdbpoke
        sym = dict((l.split()[1], int(l.split()[0], 16)) for l in open(card + '/ML/modules/EOSM_202.sym') if len(l.split()) == 2)
        names = val.split(',')
        addrs = [int(n, 16) if n.startswith('0x') else sym[n] for n in names]
        print('peek', ' '.join('%s=%#x' % (n, v) for n, v in zip(names, gdbpoke.peek(1234, addrs))), flush=True)
    elif kind == 'regs':
        sys.path.insert(0, EMU); import gdbpoke
        for _ in range(int(val or 1)):
            r = gdbpoke.regs(1234)
            print('regs pc=%#x lr=%#x sp=%#x r0-r6=%s' % (r[15], r[14], r[13], ' '.join(hex(x) for x in r[:7])), flush=True)
            time.sleep(0.3)
    elif kind == 'sample':
        sys.path.insert(0, EMU); import gdbpoke, collections
        smp = gdbpoke.sample(1234, int(val or 20))
        c = collections.Counter((n, m) for _, m, n in smp)
        print('sample', dict(c), [hex(pc) for pc, _, _ in smp[:12]], flush=True)
    elif kind == 'stack':
        sys.path.insert(0, EMU); import gdbpoke
        for a, w, t in gdbpoke.stack_strings(1234, int(val or 64)):
            print('stack %#x %#010x %s' % (a, w, t), flush=True)
    elif kind == 'shot':
        ppm = '%s/%s.ppm' % (out, val)
        mon('screendump ' + ppm)
        for _ in range(150):
            if os.path.exists(ppm) and os.path.getsize(ppm) > 1000000:
                break
            time.sleep(0.1)
        time.sleep(0.3)
        Image.open(ppm).save('%s/%s.png' % (out, val))
        os.remove(ppm)
        print('shot', val, flush=True)
mon('quit')
try:
    p.wait(timeout=10)
except subprocess.TimeoutExpired:
    p.kill()
