"""Local-only source tweaks so FilmGate's core compiles with clang (emulator testing only, never committed)."""
import sys, re
root = sys.argv[1]
def edit(path, old, new, count=1):
    p = root + '/' + path; s = open(p).read()
    if new in s: return
    assert s.count(old) >= 1, (path, old[:50]); s = s.replace(old, new, count); open(p, 'w').write(s)
# 1. naked function with C code (GCC tolerates it)
edit('src/backtrace.c', 'void __attribute__((naked)) backtrace_getstr', 'void backtrace_getstr')
# 2. GCC-only register spelling in inline asm
p = root + '/src/arm-mcr.h'; t = open(p).read()
t = t.replace('%%lr', 'lr').replace('%%sp', 'sp').replace('%%pc', 'pc'); open(p, 'w').write(t)
# 3. nested function (GCC extension) in zebra.c -> file-scope static
p = root + '/src/zebra.c'; s = open(p).read()
m = re.search(r'\n    void busy_vsync\(int hd, int timeout_ms\)\n    \{.*?\n    \}\n', s, re.S)
if m:
    body = m.group(0)
    s = s.replace(body, '\n')
    fn = re.sub(r'\n    ', '\n', body).replace('\nvoid busy_vsync', '\nstatic void busy_vsync')
    anchor = s.index('    uint16_t*       lvr = (uint16_t*) lv->vram;')
    fstart = s.rfind('\n}\n', 0, anchor) + 3
    s = s[:fstart] + '#if defined(CONFIG_EOSM)' + fn + '#endif\n' + s[fstart:]
    open(p, 'w').write(s)
# 4. asm with fixed labels must not be duplicated by inlining
edit('src/chdk-dng.c', 'void FAST reverse_bytes_order(char* buf, int32_t count)', 'void __attribute__((noinline)) FAST reverse_bytes_order(char* buf, int32_t count)')
# 5. installer: naked function with C code
edit('src/installer.c', '__attribute__((noreturn,noinline,naked))', '__attribute__((noreturn,noinline))')
# 6. bench: asm with fixed labels must not be duplicated
edit('modules/bench/mem_perf.c', 'static void mem_perf_asm_128(', 'static void __attribute__((noinline)) mem_perf_asm_128(')
# 7. module string placeholders (as the GitHub workflow does)
import os
for d in os.listdir(root + '/modules'):
    if os.path.isfile(root + '/modules/' + d + '/Makefile'):
        open(root + '/modules/' + d + '/module_strings.h', 'w').write('#define MODULE_STRINGS() \\\n    MODULE_STRINGS_START() \\\n    MODULE_STRINGS_END()\n')
# 8. modules/checkdep.py is Python 2: convert its print statements
import re as _re
p = root + '/modules/checkdep.py'; t = open(p).read()
t = _re.sub(r'^(\s*)print (.+?),\s*$', r'\1print(\2, end=" ")', t, flags=_re.M)
t = _re.sub(r'^(\s*)print (.+)$', r'\1print(\2)', t, flags=_re.M)
t = _re.sub(r'^(\s*)print\s*$', r'\1print()', t, flags=_re.M)
open(p, 'w').write(t)
print('ok')
