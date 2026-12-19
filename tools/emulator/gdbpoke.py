"""Minimal GDB remote client: halt the virtual camera, write 32-bit words, resume."""
import socket, time
def _pkt(s, data):
    cs = sum(data.encode()) & 0xff
    s.send(('$%s#%02x' % (data, cs)).encode())
    return _read(s)
def _read(s, timeout=3.0):
    s.settimeout(timeout); buf = b''
    try:
        while True:
            d = s.recv(4096)
            if not d: break
            buf += d
            if b'#' in buf and len(buf.split(b'#')[-1]) >= 2: break
    except socket.timeout:
        pass
    if buf.startswith(b'+') or b'$' in buf: s.send(b'+')
    return buf.decode('latin1')
def poke(port, writes):
    s = socket.create_connection(('127.0.0.1', port))
    s.send(b'\x03'); _read(s)
    out = []
    for addr, val in writes:
        hexval = val.to_bytes(4, 'little').hex()
        out.append(_pkt(s, 'M%x,4:%s' % (addr, hexval)))
    s.send(b'$c#63')
    time.sleep(0.2)
    s.close()
    return out

def _halt(port):
    s = socket.create_connection(('127.0.0.1', port))
    s.send(b'\x03'); _read(s)
    return s
def _cont(s):
    s.send(b'$c#63'); time.sleep(0.2); s.close()
def _rd(s, addr, n):
    r = _pkt(s, 'm%x,%x' % (addr, n))
    h = r[r.index('$')+1:r.index('#')]
    return bytes.fromhex(h)
def _w32(s, addr): return int.from_bytes(_rd(s, addr, 4), 'little')
def _str(s, addr, n=32):
    b = _rd(s, addr, n); return b.split(b'\0')[0].decode('latin1')

def select_menu(port, root_ptr_addr, name):
    """Walk ML's top-level menu list (struct menu: next +0, name +8, selected +0x18) and select `name`."""
    s = _halt(port)
    try:
        m = _w32(s, root_ptr_addr); seen = []; target = None; n = 0
        while m and n < 80:
            nm = _str(s, _w32(s, m + 8)); sel = _w32(s, m + 0x18)
            seen.append((nm, sel, m))
            if nm == name: target = m
            m = _w32(s, m); n += 1
        if target:
            for nm, sel, addr in seen:
                if sel and addr != target: _pkt(s, 'M%x,4:00000000' % (addr + 0x18))
            _pkt(s, 'M%x,4:01000000' % (target + 0x18))
        return [x[0] + ('*' if x[1] else '') for x in seen], bool(target)
    finally:
        _cont(s)

def menu_root_ptr(port, fn_addr):
    """menu_get_root() is 'ldr r3,[pc,#imm]; ldr r0,[r3,#off]; bx lr': return the address it reads."""
    s = _halt(port)
    try:
        w0 = _w32(s, fn_addr); w1 = _w32(s, fn_addr + 4)
        lit = _w32(s, fn_addr + 8 + (w0 & 0xfff))
        return lit + (w1 & 0xfff)
    finally:
        _cont(s)

def peek(port, addrs):
    """read one 32-bit word at each address"""
    s = _halt(port)
    vals = [_w32(s, a) for a in addrs]
    _cont(s)
    return vals

def regs(port):
    """halt, read r0-r15 and cpsr, resume"""
    s = _halt(port)
    r = _pkt(s, 'g')
    h = r[r.index('$')+1:r.index('#')]
    vals = [int.from_bytes(bytes.fromhex(h[i*8:i*8+8]), 'little') for i in range(16)]
    _cont(s)
    return vals

def sample(port, n=20, gap=0.2):
    """n samples of (pc, current DryOS task name) - EOS M: current task pointer at 0x3DE78"""
    out = []
    for _ in range(n):
        s = _halt(port)
        r = _pkt(s, 'g'); h = r[r.index('$')+1:r.index('#')]
        pc = int.from_bytes(bytes.fromhex(h[15*8:16*8]), 'little')
        cpsr = int.from_bytes(bytes.fromhex(h[25*8:26*8]), 'little') if len(h) >= 26*8 else 0
        t = _w32(s, 0x3DE78)
        name = '?'
        for off in (0x24, 0x20, 0x28, 0x2C, 0x30, 0x18):
            p = _w32(s, t + off)
            if 0x1000 < p < 0x20000000 or p >= 0xFF000000:
                nm = _str(s, p, 24)
                if nm and all(32 <= ord(c) < 127 for c in nm) and len(nm) > 2:
                    name = nm; break
        _cont(s)
        out.append((pc, cpsr & 0x1f, name))
        time.sleep(gap)
    return out

def stack_strings(port, n=64):
    """halt; read n stack words and any strings they point to (RAM or ROM)"""
    s = _halt(port)
    r = _pkt(s, 'g'); h = r[r.index('$')+1:r.index('#')]
    sp = int.from_bytes(bytes.fromhex(h[13*8:14*8]), 'little')
    out = []
    for i in range(n):
        w = _w32(s, sp + 4*i)
        txt = ''
        if 0x1000 < w < 0x10000000 or w >= 0xFF000000:
            try:
                t = _str(s, w, 64)
                if len(t) > 3 and all(32 <= ord(c) < 127 for c in t): txt = t
            except Exception: pass
        out.append((sp + 4*i, w, txt))
    _cont(s)
    return out
