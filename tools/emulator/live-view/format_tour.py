#!/usr/bin/env python3
"""Every FilmGate format and frame on the virtual EOS M (emulator-only build with the stand-in
Live View).  Prints the drive.py steps; shots are named NN_std_fmt_frame.
Movie tab rows: 0 Standard, 1 Film Format, 2 Frame."""
STDS = [('FILM', [3, 2, 4, 4, 2, 2]), ('VIDEO', [2, 2, 2, 2, 2]), ('FSW', [4, 1])]
steps, n, row = [], 0, 0
def goto(r):
    global row
    while row < r: steps.append('key:down'); row += 1
    while row > r: steps.append('key:up'); row -= 1
def shot(name, settle=9):
    global n
    steps.append('key:m'); steps.append('wait:%d' % settle)
    steps.append('shot:%02d_%s' % (n, name)); n += 1
    steps.append('key:m'); steps.append('wait:2'); steps.append('tab:Movie')
steps += ['wait:12', 'key:m', 'wait:2', 'tab:Movie']
for si, (std, counts) in enumerate(STDS):
    if si:
        goto(0); steps.append('key:right'); steps.append('wait:2')
    for fi, cnt in enumerate(counts):
        if fi:
            goto(1); steps.append('key:right'); steps.append('wait:2')
        goto(2)
        for k in range(cnt):
            # Frame row: cnt presses cycle through every frame once (wraps)
            steps.append('key:right'); steps.append('wait:1')
            shot('%s_f%d_k%d' % (std, fi, k))
            goto(2)
print(' '.join(steps))
