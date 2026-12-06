#!/usr/bin/env python3
"""Reports the Dolby Atmos (JOC) signalling of an E-AC-3 elementary stream.

Structure only: the EMDF containers (ETSI TS 102 366 annex H) found in every frame, their payloads
(OAMD id 11, JOC id 14 - ETSI TS 103 420 table 55), the JOC header / info fields (TS 103 420 6.2) and the
OAMD header (5.5.2). The JOC matrices and the object positions are NOT decoded (no audio is produced).

usage: atmos_info.py file.eac3 [--frames N] [-v]"""
import sys, collections, argparse

class Bits:
    def __init__(s, data, start=0, nbits=None): s.d = data; s.p = start; s.n = len(data) * 8 if nbits is None else start + nbits
    def get(s, n):
        if s.p + n > s.n: raise EOFError
        v = 0
        for _ in range(n):
            v = (v << 1) | ((s.d[s.p >> 3] >> (7 - (s.p & 7))) & 1); s.p += 1
        return v
    def vbits(s, n):                       # variable_bits(n), TS 102 366 H.2.2
        v = 0
        while True:
            v += s.get(n)
            if not s.get(1): return v
            v = (v << n) + (1 << n)
    def left(s): return s.n - s.p

def frames(d):
    p = 0
    while p + 8 < len(d) and d[p:p+2] == b'\x0b\x77':
        fs = ((((d[p+2] & 7) << 8) | d[p+3]) + 1) * 2
        yield p, d[p:p+fs]; p += fs

def bsi_addbsi(f):
    """E-AC-3 independent frame: returns (acmod, lfe, nblocks, addbsi bytes or None)"""
    b = Bits(f[:96]); b.get(16); strm = b.get(2); b.get(3 + 11 + 2); nbc = b.get(2); acmod = b.get(3); lfe = b.get(1); b.get(5)
    nb = [1, 2, 3, 6][nbc]
    for _ in range(1 if acmod else 2):
        b.get(5)
        if b.get(1): b.get(8)
    if strm == 1:
        if b.get(1): b.get(16)
    if b.get(1):
        if acmod > 2:
            b.get(2)
            if acmod & 1: b.get(6)
            if acmod & 4: b.get(6)
        if lfe and b.get(1): b.get(5)
        if strm == 0:
            for _ in range(1 if acmod else 2):
                if b.get(1): b.get(6)
            if b.get(1): b.get(6)
            m = b.get(2)
            if m == 1: b.get(5)
            elif m == 2: b.get(12)
            elif m == 3: b.get((b.get(5) + 2) * 8)
            if acmod < 2:
                for _ in range(1 if acmod else 2):
                    if b.get(1): b.get(14)
            if b.get(1):
                for _ in range(nb):
                    if nb == 1 or b.get(1): b.get(5)
    if b.get(1):
        b.get(5)
        if acmod == 2: b.get(4)
        if acmod >= 6: b.get(2)
        for _ in range(1 if acmod else 2):
            if b.get(1): b.get(8)
        b.get(1)
    if strm == 0 and nb != 6: b.get(1)
    add = None
    if b.get(1):
        n = b.get(6) + 1; add = bytes(b.get(8) for _ in range(n))
    return acmod, lfe, nb, add

def parse_emdf(bits_all, start):
    """Parses an emdf_container() whose syncword starts at bit `start`. Returns (container dict) or None."""
    b = Bits(bits_all); b.p = start
    try:
        if b.get(16) != 0x5838: return None
        length = b.get(16)
        end = b.p + length * 8
        if end > b.n: return None
        ver = b.get(2)
        if ver == 3: ver += b.vbits(2)
        key = b.get(3)
        if key == 7: key += b.vbits(3)
        if ver != 0: return None
        payloads = []
        while True:
            pid = b.get(5)
            if pid == 0: break
            if pid == 31: pid += b.vbits(5)
            cfg = {}
            if b.get(1): cfg['smploffst'] = b.get(11); b.get(1)
            if b.get(1): cfg['duration'] = b.vbits(11)
            if b.get(1): cfg['groupid'] = b.vbits(2)
            if b.get(1): b.vbits(8)
            if not b.get(1):                                   # discard_unknown_payload == 0
                aligned = 0
                if 'smploffst' not in cfg:
                    aligned = b.get(1)
                    if aligned: b.get(2)                       # create_duplicate, remove_duplicate
                if 'smploffst' in cfg or aligned: b.get(7)     # priority(5) + proc_allowed(2)
            size = b.vbits(8)
            if b.p + size * 8 > end: return None
            payloads.append((pid, cfg, b.p, size))
            b.p += size * 8
            b.p = (b.p + 7) & ~7 if False else b.p
        return dict(length=length, key=key, payloads=payloads, bits=(start, end))
    except EOFError:
        return None

JOC_DMX = {0: 5, 1: 7, 2: 7, 3: 5, 4: 7}       # TS 103 420 table 48 (channels of the downmix)
JOC_BANDS = [1, 3, 5, 7, 9, 12, 15, 23]         # table 50

def parse_joc(bits_all, pos, size):
    b = Bits(bits_all, pos, size * 8); r = {}
    r['dmx_config'] = b.get(3); r['num_objects'] = b.get(6) + 1; ext = b.get(3); r['ext_config'] = ext
    r['clipgain_x'] = b.get(3); r['clipgain_y'] = b.get(5); r['seq_count'] = b.get(10)
    objs = []
    for o in range(r['num_objects']):
        present = b.get(1)
        if not present: objs.append(None); continue
        nb = JOC_BANDS[b.get(3)]; sparse = b.get(1); nq = b.get(1)
        slope = b.get(1); ndp_bits = b.get(1); ndp = ndp_bits + 1
        offs = [b.get(5) for _ in range(ndp)] if slope else []
        objs.append(dict(bands=nb, sparse=sparse, quant=96 if nq == 0 else 192, slope=slope, dpoints=ndp, offsets=offs))
    r['objects'] = objs
    r['info_bits'] = b.p
    return r

def parse_oamd(bits_all, pos, size):
    b = Bits(bits_all, pos, size * 8); r = {}
    v = b.get(2)
    if v == 3: v += b.get(3)
    n = b.get(5)
    if n == 31: n += b.get(7)
    r['version'] = v; r['object_count'] = n + 1 if False else n
    return r

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('file'); ap.add_argument('--frames', type=int, default=0); ap.add_argument('-v', action='store_true')
    a = ap.parse_args()
    d = open(a.file, 'rb').read()
    S = '0101100000111000'
    nfr = nemdf = 0; pids = collections.Counter(); addbsi = collections.Counter(); layouts = collections.Counter()
    jocs = []; objcount = collections.Counter(); present = collections.Counter(); sizes = collections.defaultdict(list); noemdf = []
    seq = []; oamd_hdr = collections.Counter()
    for k, (p, f) in enumerate(frames(d)):
        if a.frames and k >= a.frames: break
        nfr += 1
        try: acmod, lfe, nb, add = bsi_addbsi(f)
        except EOFError: continue
        layouts[(acmod, lfe, nb)] += 1; addbsi[add.hex() if add else None] += 1
        bits = ''.join(f'{x:08b}' for x in f); raw = f
        found = None; i = bits.find(S)
        while i >= 0 and not found:
            c = parse_emdf(raw, i)
            if c and c['payloads']: found = c
            i = bits.find(S, i + 1)
        if not found: noemdf.append(k); continue
        nemdf += 1
        for pid, cfg, pos, size in found['payloads']:
            pids[pid] += 1; sizes[pid].append(size)
            if pid == 14:
                try:
                    j = parse_joc(raw, pos, size); jocs.append(j); seq.append(j['seq_count'])
                    objcount[j['num_objects']] += 1; present[sum(1 for o in j['objects'] if o)] += 1
                except EOFError: pass
            if pid == 11:
                try: o = parse_oamd(raw, pos, size); oamd_hdr[(o['version'], o['object_count'])] += 1
                except EOFError: pass
    print(f'frames analysed          : {nfr}')
    print(f'frame layouts (acmod,lfe,blocks): {dict(layouts)}')
    print(f'addbsi bytes             : {dict(addbsi)}  (byte0 bit0 = flag_ec3_extension_type_a, byte1 = JOC complexity index)')
    print(f'frames with an EMDF container: {nemdf} ({100.0*nemdf/max(nfr,1):.1f} %)' + (f'   missing: {noemdf[:8]}' if noemdf else ''))
    names = {11: 'OAMD (object audio metadata)', 14: 'JOC (joint object coding)'}
    for pid, n in sorted(pids.items()):
        s = sizes[pid]; print(f'  payload id {pid:2d} {names.get(pid, "?")}: {n} frames, size min/avg/max = {min(s)}/{sum(s)//len(s)}/{max(s)} bytes')
    if jocs:
        j0 = jocs[0]
        print(f'JOC: downmix config idx {j0["dmx_config"]} -> {JOC_DMX.get(j0["dmx_config"], "?")} channels; objects/frame {dict(objcount)}; '
              f'active objects/frame {dict(sorted(present.items()))}')
        print(f'     ext_config {j0["ext_config"]}, clipgain {j0["clipgain_x"]}/{j0["clipgain_y"]}, seq_count {seq[0]}..{seq[min(len(seq)-1, 5)]} ... {seq[-1]}'
              f' (consecutive: {sum(1 for x, y in zip(seq, seq[1:]) if (y - x) % 1024 == 1)}/{max(len(seq)-1,0)})')
        bands = collections.Counter(o['bands'] for j in jocs for o in j['objects'] if o)
        sp = collections.Counter(o['sparse'] for j in jocs for o in j['objects'] if o)
        dp = collections.Counter(o['dpoints'] for j in jocs for o in j['objects'] if o)
        print(f'     bands {dict(bands)}; sparse {dict(sp)}; data points {dict(dp)}')
    if oamd_hdr: print(f'OAMD header (version, object_count_bits): {dict(oamd_hdr)}')

if __name__ == '__main__':
    main()
