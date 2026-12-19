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
