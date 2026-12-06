#!/usr/bin/env python3
"""Interleaves a plain AC-3 core and a stream of dependent E-AC-3 frames into a Dolby Digital Plus
extended-layout elementary stream: [AC-3 core][dependent frame] per access unit (like a real DD+ 7.1 file).
  core.ac3 : 5.1 AC-3, 640 kb/s, 48 kHz (2560-byte frames, 6 blocks)   e.g. ffmpeg -c:a ac3 -b:a 640k
  dep.eac3 : dependent frames, 6 blocks each                          e.g. gen_eac3.py --chanmap 0x0100
usage: make_dd71.py core.ac3 dep.eac3 out.eac3"""
import sys

def frames_ac3(d):
    out, p = [], 0
    while p + 2560 <= len(d) and d[p:p+2] == b'\x0b\x77':
        out.append(d[p:p+2560]); p += 2560
    return out

def frames_eac3(d):
    out, p = [], 0
    while p + 8 <= len(d) and d[p:p+2] == b'\x0b\x77':
        fs = ((((d[p+2] & 7) << 8) | d[p+3]) + 1) * 2
        out.append(d[p:p+fs]); p += fs
    return out

core = frames_ac3(open(sys.argv[1], 'rb').read())
dep = frames_eac3(open(sys.argv[2], 'rb').read())
n = min(len(core), len(dep))
with open(sys.argv[3], 'wb') as o:
    for i in range(n):
        o.write(core[i]); o.write(dep[i])
print(n, 'access units')
