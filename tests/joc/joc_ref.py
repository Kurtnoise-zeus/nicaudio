#!/usr/bin/env python3
"""Reference model for the Dolby Atmos (JOC) support of NicAudio - ETSI TS 103 420 V1.2.1 / TS 102 366 annex H.

Independent of the C code in src/libjoc (written separately, from the standard). It provides:
  * the normative tables, read from src/libjoc/ts_103420_tables.c (the unmodified file from the ETSI zip)
  * Huffman decode / encode for the JOC trees (annex A.1), with completeness checks
  * the QMF analysis / synthesis of clause 7, including the correction of the synthesis phase (see README)
  * a WRITER that produces synthetic E-AC-3 syncframes carrying an EMDF container with JOC + OAMD payloads of
    known content, and the expected `jocdump --dump` text for them (ground truth for the C parser)

usage:
  joc_ref.py selftest                       tables + QMF checks (prints delay / SNR)
  joc_ref.py gen OUT.eac3 OUT.expected [--frames N] [--seed S] [--oamd-opts K] [--codecdata spec|varbits]
"""
import argparse, copy, math, os, random, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
TABLES_C = os.path.join(HERE, '..', '..', 'src', 'libjoc', 'ts_103420_tables.c')

# ------------------------------------------------------------------------------------------------- tables
def _c_array(src, name):
    m = re.search(name + r'\s*\[[^\]]*\](?:\[2\])?\s*=\s*\{(.*?)\};', src, re.S)
    if not m: raise SystemExit(f'{name} not found in {TABLES_C}')
    return [float(x) for x in re.findall(r'[-+]?\d+\.?\d*(?:[eE][-+]?\d+)?', m.group(1))]

_src = open(TABLES_C).read()
HUFF = {}
for _n in ('coarse_generic', 'fine_generic', 'coarse_coeff_sparse', 'fine_coeff_sparse',
           '5ch_pos_index_sparse', '7ch_pos_index_sparse'):
    v = [int(x) for x in _c_array(_src, 'joc_huff_code_' + _n)]
    HUFF[_n] = list(zip(v[0::2], v[1::2]))
QWIN = _c_array(_src, 'prot64')

def huff_table(kind, mode):
    """get_joc_huff_code(mode, type): MTX/VEC with mode = joc_num_quant_idx, IDX with mode = joc_num_channels"""
    if kind == 'IDX': return HUFF['5ch_pos_index_sparse' if mode == 5 else '7ch_pos_index_sparse']
    if kind == 'VEC': return HUFF['fine_coeff_sparse' if mode else 'coarse_coeff_sparse']
    return HUFF['fine_generic' if mode else 'coarse_generic']

def huff_codes(tree):
    codes = {}
    def walk(node, prefix):
        for bit in (0, 1):
            v = tree[node][bit]
            if v > 0: walk(v, prefix + str(bit))
            else: codes[-v - 1] = prefix + str(bit)
    walk(0, '')
    return codes

_CODES = {k: huff_codes(t) for k, t in HUFF.items()}
def huff_encode(tree, value):
    for k, t in HUFF.items():
        if t is tree: return _CODES[k][value]
    raise KeyError

# Table 54 transcribed again here, independently of src/libjoc/joc.c (columns 23 15 12 9 7 5 3 1 bands)
T54 = [((0, 0), (0, 0, 0, 0, 0, 0, 0, 0)), ((1, 1), (1, 1, 1, 1, 1, 1, 0, 0)), ((2, 2), (2, 2, 2, 2, 2, 1, 0, 0)),
       ((3, 3), (3, 3, 3, 3, 2, 2, 1, 0)), ((4, 4), (4, 4, 4, 3, 3, 2, 1, 0)), ((5, 5), (5, 5, 4, 4, 3, 2, 1, 0)),
       ((6, 6), (6, 6, 5, 4, 3, 2, 1, 0)), ((7, 7), (7, 7, 5, 5, 3, 2, 1, 0)), ((8, 8), (8, 8, 6, 5, 4, 2, 1, 0)),
       ((9, 9), (9, 9, 6, 6, 4, 3, 1, 0)), ((10, 10), (10, 9, 6, 6, 4, 3, 1, 0)), ((11, 11), (11, 10, 7, 6, 4, 3, 1, 0)),
       ((12, 13), (12, 10, 7, 6, 4, 3, 1, 0)), ((14, 15), (13, 11, 8, 7, 5, 3, 2, 0)), ((16, 17), (14, 11, 8, 7, 5, 3, 2, 0)),
       ((18, 19), (15, 12, 9, 7, 5, 3, 2, 0)), ((20, 22), (16, 12, 9, 7, 5, 3, 2, 0)), ((23, 25), (17, 13, 10, 8, 6, 4, 2, 0)),
       ((26, 29), (18, 13, 10, 8, 6, 4, 2, 0)), ((30, 34), (19, 13, 10, 8, 6, 4, 2, 0)), ((35, 40), (20, 14, 11, 8, 6, 4, 2, 0)),
       ((41, 47), (21, 14, 11, 8, 6, 4, 2, 0)), ((48, 63), (22, 14, 11, 8, 6, 4, 2, 0))]
NUM_BANDS = [1, 3, 5, 7, 9, 12, 15, 23]
def sb_to_pb(bands_idx, sb):
    for (a, b), row in T54:
        if a <= sb <= b: return row[7 - bands_idx]

# ------------------------------------------------------------------------------------------------- QMF (clause 7)
def qmf_matrices(synthesis_offset=-255):
    """Analysis per pseudocode 12; synthesis phase (2j + synthesis_offset). The standard prints 2j - 2n - 1 = 2j - 129,
    which does not reconstruct; 2j - 4n + 1 = 2j - 255 does (unity gain, 577 samples delay)."""
    import numpy as np
    n = 64; j = np.arange(2 * n); k = np.arange(n)
    M = np.exp(1j * np.pi * np.outer(k + 0.5, j - 0.5) / n)
    N = np.exp(1j * np.pi / (4 * n) * np.outer(2 * j + synthesis_offset, 2 * k + 1)) / n
    return M, N

class QmfAnalysis:
    def __init__(s):
        import numpy as np
        s.np = np; s.buf = np.zeros(640); s.W = np.array(QWIN); s.M, _ = qmf_matrices()
    def __call__(s, pcm64):
        np = s.np
        s.buf[64:] = s.buf[:576].copy(); s.buf[:64] = pcm64[::-1]
        u = (s.buf * s.W).reshape(5, 128).sum(0)
        return s.M @ u

class QmfSynthesis:
    def __init__(s, synthesis_offset=-255):
        import numpy as np
        s.np = np; s.buf = np.zeros(1280); s.W = np.array(QWIN); _, s.N = qmf_matrices(synthesis_offset)
    def __call__(s, Q):
        np = s.np
        s.buf[128:] = s.buf[:1152].copy(); s.buf[:128] = np.real(s.N @ Q)
        g = np.empty(640)
        for jj in range(5):
            g[128 * jj:128 * jj + 64] = s.buf[256 * jj:256 * jj + 64]
            g[128 * jj + 64:128 * jj + 128] = s.buf[256 * jj + 192:256 * jj + 256]
        return (g * s.W).reshape(10, 64).sum(0)

def qmf_roundtrip_check(synthesis_offset=-255, seed=1):
    import numpy as np
    x = np.random.default_rng(seed).standard_normal(64 * 300)
    a, s = QmfAnalysis(), QmfSynthesis(synthesis_offset); y = np.zeros_like(x)
    for t in range(0, len(x), 64): y[t:t + 64] = s(a(x[t:t + 64]))
    d = max(range(0, 1300), key=lambda D: abs(float(np.dot(x[:len(x) - D], y[D:]))))
    ref = x[:len(x) - d]; out = y[d:]; g = float(np.dot(ref, out) / np.dot(ref, ref))
    e = (out - g * ref)[2000:]
    return d, g, 10 * math.log10(float(np.mean((g * ref[2000:]) ** 2) / np.mean(e ** 2)))

# ------------------------------------------------------------------------------------------------- bit writer
class BitWriter:
    def __init__(s): s.bits = []
    def put(s, v, n):
        for i in range(n - 1, -1, -1): s.bits.append((v >> i) & 1)
    def code(s, bitstring): s.bits.extend(int(c) for c in bitstring)
    def vbits(s, v, n):
        """variable_bits(n) encoder (TS 102 366 table H.2.1)"""
        g, off = 1, 0
        while v >= off + (1 << (n * g)): off += 1 << (n * g); g += 1
        e = v - off
        for i in range(g - 1, -1, -1):
            s.put((e >> (n * i)) & ((1 << n) - 1), n); s.put(1 if i else 0, 1)
    def align(s):
        while len(s.bits) % 8: s.bits.append(0)
    def __len__(s): return len(s.bits)
    def tobytes(s):
        b = s.bits + [0] * (-len(s.bits) % 8)
        return bytes(int(''.join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))

# ------------------------------------------------------------------------------------------------- JOC writer
NUM_CH = {0: 5, 1: 7, 2: 7, 3: 5, 4: 7}

def gen_joc(rng, seq):
    j = dict(dmx=rng.choice([0, 1, 2, 3, 4]), nobj=rng.randint(1, 16), cx=rng.randint(0, 7), cy=rng.randint(0, 31), seq=seq)
    nch = NUM_CH[j['dmx']]; j['nch'] = nch; objs = []
    for o in range(j['nobj']):
        if rng.random() < 0.15: objs.append(None); continue
        ob = dict(bi=rng.randint(0, 7), sparse=rng.randint(0, 1), q=rng.randint(0, 1), slope=rng.randint(0, 1), ndp=rng.randint(1, 2))
        ob['nb'] = NUM_BANDS[ob['bi']]; nq = 192 if ob['q'] else 96
        ob['offs'] = sorted(rng.randint(1, 24) for _ in range(ob['ndp'])) if ob['slope'] else []
        small = lambda m: rng.choice([0, 0, 0, 1, m - 1, rng.randint(0, m - 1)])
        ob['vals'] = []
        for dp in range(ob['ndp']):
            if ob['sparse']:
                idx = [rng.randint(0, nch - 1)] + [small(nch) for _ in range(ob['nb'] - 1)]
                vec = [small(nq) for _ in range(ob['nb'])]
                ob['vals'].append(('s', idx, vec))
            else:
                ob['vals'].append(('f', [[small(nq) for _ in range(ob['nb'])] for _ in range(nch)]))
        objs.append(ob)
    j['objs'] = objs
    w = BitWriter()
    w.put(j['dmx'], 3); w.put(j['nobj'] - 1, 6); w.put(0, 3)                    # joc_header
    w.put(j['cx'], 3); w.put(j['cy'], 5); w.put(seq, 10)                         # joc_info
    for ob in objs:
        w.put(ob is not None, 1)
        if ob is None: continue
        w.put(ob['bi'], 3); w.put(ob['sparse'], 1); w.put(ob['q'], 1)
        w.put(ob['slope'], 1); w.put(ob['ndp'] - 1, 1)
        for t in ob['offs']: w.put(t - 1, 5)
    for ob in objs:                                                              # joc_data
        if ob is None: continue
        for v in ob['vals']:
            if v[0] == 's':
                w.put(v[1][0], 3)
                for c in v[1][1:]: w.code(huff_encode(huff_table('IDX', nch), c))
                for c in v[2]: w.code(huff_encode(huff_table('VEC', ob['q']), c))
            else:
                for row in v[1]:
                    for c in row: w.code(huff_encode(huff_table('MTX', ob['q']), c))
    w.align()
    return j, w.tobytes()

def joc_dequant(j, opts):
    """Pseudocodes 2, 3, 5 with the readings selected by opts (same bit values as JOC_OPT_* in joc.h)."""
    out = {}
    nch = j['nch']
    for o, ob in enumerate(j['objs']):
        if ob is None: continue
        nq = 192 if ob['q'] else 96; step = 820 / (4096 * (1 + ob['q'])); nb = ob['nb']
        for dp, v in enumerate(ob['vals']):
            q = [[0] * nb for _ in range(nch)]
            if v[0] == 's':
                offset = 100 if ob['q'] else 50; fill = nq // 2 if opts & 2 else offset
                idx, vec = v[1], v[2]; carrier = 0; value = 0
                for pb in range(nb):
                    if pb == 0: carrier = idx[0]
                    elif opts & 1: carrier = (carrier + idx[pb]) % nch
                    else: carrier = (idx[pb - 1] + idx[pb]) % nch
                    if pb == 0: value = (offset + vec[0]) % nq
                    elif opts & 4: value = (value + vec[pb]) % nq
                    else: value = (q[carrier][pb - 1] + vec[pb]) % nq
                    for ch in range(nch): q[ch][pb] = value if ch == carrier else fill
            else:
                for ch in range(nch):
                    q[ch][0] = (nq // 2 + v[1][ch][0]) % nq
                    for pb in range(1, nb): q[ch][pb] = (q[ch][pb - 1] + v[1][ch][pb]) % nq
            out[(o, dp)] = [[(q[ch][pb] - nq // 2) * step for pb in range(nb)] for ch in range(nch)]
    return out

def joc_dump(j, exact=1):
    L = [f"joc dmx={j['dmx']} ch={j['nch']} objects={j['nobj']} ext=0 clipgain={j['cx']},{j['cy']} seq={j['seq']} exact={exact}"]
    for o, ob in enumerate(j['objs']):
        if ob is None: L.append(f'joc_obj {o} present=0'); continue
        L.append(f"joc_obj {o} present=1 bands={ob['nb']} sparse={ob['sparse']} quant={ob['q']} slope={ob['slope']} "
                 f"dpoints={ob['ndp']} offsets={','.join(map(str, ob['offs'])) or '-'}")
        for dp, v in enumerate(ob['vals']):
            if v[0] == 's': L.append(f"joc_val {o} {dp} idx={','.join(map(str, v[1]))} vec={','.join(map(str, v[2]))}")
            else: L.append(f"joc_val {o} {dp} mtx={';'.join(','.join(map(str, r)) for r in v[1])}")
    for opts in (0, 7):
        dq = joc_dequant(j, opts)
        for (o, dp), m in sorted(dq.items()):
            L.append(f'joc_dq {opts} {o} {dp} ' + ';'.join(','.join(f'{x:.6f}' for x in r) for r in m))
    return L

# ------------------------------------------------------------------------------------------------- OAMD writer
LABELS = ['L', 'R', 'C', 'LFE', 'Ls', 'Rs', 'Lb', 'Rb', 'Tfl', 'Tfr', 'Tsl', 'Tsr', 'Tbl', 'Tbr', 'Lw', 'Rw', 'LFE2']
STD_BED = {9: ['L', 'R'], 8: ['C'], 7: ['LFE'], 6: ['Ls', 'Rs'], 5: ['Lb', 'Rb'], 4: ['Tfl', 'Tfr'], 3: ['Tsl', 'Tsr'],
           2: ['Tbl', 'Tbr'], 1: ['Lw', 'Rw'], 0: ['LFE2']}
NONSTD_BED = {16: 'L', 15: 'R', 14: 'C', 13: 'LFE', 12: 'Ls', 11: 'Rs', 10: 'Lb', 9: 'Rb', 8: 'Tfl', 7: 'Tfr', 6: 'Tsl',
              5: 'Tsr', 4: 'Tbl', 3: 'Tbr', 2: 'Lw', 1: 'Rw', 0: 'LFE2'}
ISF = [4, 8, 10, 14, 15, 30]
SO_IDX = [8, 16, 18, 24]
RAMP_IDX = [32, 64, 128, 256, 320, 480, 1000, 1001, 1024, 1600, 1601, 1602, 1920, 2000, 2002, 2048]
DIST = [1.1, 1.3, 1.6, 2.0, 2.5, 3.2, 4.0, 5.0, 6.3, 7.9, 10.0, 12.6, 15.8, 20.0, 25.1, 50.1]
DEPTH = [0.25, 0.5, 1.0, 2.0]

def put_flags(w, flags, n, opts):
    """flags: dict index -> 0/1; writes the n-bit field so that the C reader with the same opts finds them."""
    v = 0
    for i, f in flags.items():
        if f: v |= 1 << ((n - 1 - i) if opts & 1 else i)
    w.put(v, n)

def default_obj():
    return dict(active=1, gain=0.0, prio=0.0, xb=31, yb=31, zb=0, dist=0, df=0.0, w=0.0, d=0.0, h=0.0, zone=0, elev=1,
                scr=0, sf=0.0, dpf=1.0, snap=0)

def def_basic(o): o['prio'] = 0.0; o['gain'] = -1000.0
def def_render(o):
    o.update(xb=31, yb=31, zb=0, w=0.0, d=0.0, h=0.0, zone=0, elev=1, scr=0, sf=0.0, dpf=1.0, snap=0, dist=0, df=0.0)

class OamdWriter:
    """Generates random object_audio_metadata_payload()s and tracks the decoded state like a decoder would."""
    def __init__(s, rng, opts):
        s.rng = rng; s.opts = opts; s.cur = None
        r = rng
        s.dyn_only = r.random() < 0.3
        if s.dyn_only:
            s.lfe = r.randint(0, 1); s.bed_labels = ['LFE'] if s.lfe else []; s.isf = None
            s.ndyn = r.randint(1, 15); s.content = 0
        else:
            s.lfe = 0
            s.has_beds = r.random() < 0.8; s.has_isf = r.random() < 0.2; s.has_dyn = r.random() < 0.9 or not (s.has_beds or s.has_isf)
            s.bed_desc = []; s.bed_labels = []
            if s.has_beds:
                for _ in range(r.choice([1, 1, 1, 2])):
                    kind = r.choice(['lfe', 'std', 'nonstd'])
                    if kind == 'lfe': s.bed_desc.append(('lfe',)); s.bed_labels.append('LFE')
                    elif kind == 'std':
                        idx = sorted(r.sample(range(10), r.randint(1, 4)), reverse=True)
                        s.bed_desc.append(('std', idx)); [s.bed_labels.extend(STD_BED[i]) for i in idx]
                    else:
                        idx = sorted(r.sample(range(17), r.randint(1, 5)), reverse=True)
                        s.bed_desc.append(('nonstd', idx)); s.bed_labels.extend(NONSTD_BED[i] for i in idx)
            s.isf = r.randint(0, 5) if s.has_isf else None
            s.ndyn = r.randint(1, 12) if s.has_dyn else 0
        s.nisf = ISF[s.isf] if s.isf is not None else 0
        s.count = len(s.bed_labels) + s.nisf + s.ndyn

    def frame(s):
        r = s.rng; o = s.opts; w = BitWriter()
        if s.cur is None: s.cur = [dict(default_obj()) for _ in range(s.count)]
        w.put(0, 2)                                                    # oa_md_version_bits
        if s.count - 1 >= 31: w.put(31, 5); w.put(s.count - 1 - 31, 7)
        else: w.put(s.count - 1, 5)
        w.put(s.dyn_only, 1)                                           # program_assignment
        if s.dyn_only: w.put(s.lfe, 1)
        else:
            put_flags(w, {3: s.has_beds, 2: s.has_isf, 1: s.has_dyn, 0: 0}, 4, o)
            if s.has_beds:
                w.put(r.randint(0, 1), 1)
                if len(s.bed_desc) > 1: w.put(1, 1); w.put(len(s.bed_desc) - 2, 3)
                else: w.put(0, 1)
                for d in s.bed_desc:
                    if d[0] == 'lfe': w.put(1, 1)
                    elif d[0] == 'std': w.put(0, 1); w.put(1, 1); put_flags(w, {i: 1 for i in d[1]}, 10, o)
                    else: w.put(0, 1); w.put(0, 1); put_flags(w, {i: 1 for i in d[1]}, 17, o)
            if s.has_isf: w.put(s.isf, 3)
            if s.has_dyn:
                if s.ndyn - 1 >= 31: w.put(31, 5); w.put(s.ndyn - 1 - 31, 7)
                else: w.put(s.ndyn - 1, 5)
        w.put(0, 1)                                                    # b_alternate_object_data_present
        elements = ['trim'] * (r.random() < 0.3) + ['obj'] + ['ext'] * (r.random() < 0.3)
        r.shuffle(elements)
        w.put(len(elements), 4)
        info = None
        for el in elements:
            body = BitWriter(); body.put(0, 1)                         # b_discard_unknown_element
            if el == 'obj': info = s.object_element(body)
            else: body.put(r.getrandbits(13), 13)                     # opaque content, skipped by size
            body.align()
            size = len(body) // 8
            w.put({'obj': 1, 'trim': 2, 'ext': 5}[el], 4)
            w.vbits(size - 1, 4)                                       # variable_bits_max(4, 4): same coding up to 4 groups
            w.bits.extend(body.bits)
        w.align()
        return info, w.tobytes()

    def object_element(s, w):
        r = s.rng; o = s.opts
        code = r.choice([0, 1, 2]); so = 0
        w.put(code, 2)
        if code == 1: k = r.randint(0, 3); w.put(k, 2); so = SO_IDX[k]
        elif code == 2: so = r.randint(0, 31); w.put(so, 5)
        nblk = r.randint(1, 4); w.put(nblk - 1, 3)
        offs, ramps = [], []
        for b in range(nblk):
            off = min(47, b * 12 + r.randint(0, 11)); w.put(off, 6); offs.append(off)
            rc = r.randint(0, 3); w.put(rc, 2)
            if rc < 3: ramps.append([0, 512, 1536][rc])
            elif r.random() < 0.5: k = r.randint(0, 15); w.put(1, 1); w.put(k, 4); ramps.append(RAMP_IDX[k])
            else: v = r.randint(0, 2047); w.put(0, 1); w.put(v, 11); ramps.append(v)
        if r.random() < 0.5: w.put(1, 1)
        else: w.put(0, 1); w.put(r.getrandbits(5), 5)
        nbed_isf = len(s.bed_labels) + s.nisf
        blocks = [[None] * s.count for _ in range(nblk)]
        for j in range(s.count):
            st = dict(s.cur[j])
            for b in range(nblk):
                not_active = r.random() < 0.1
                w.put(not_active, 1); st['active'] = int(not not_active)
                bs = 0 if not_active else (1 if b == 0 else r.randint(0, 3))
                if not not_active and b != 0: w.put(bs, 2)
                prev_gain = blocks[b][j - 1]['gain'] if j > 0 else 0.0
                if bs == 0: def_basic(st)
                elif bs in (1, 3):
                    fl = {1: 1, 0: 1} if bs == 1 else {1: r.randint(0, 1), 0: r.randint(0, 1)}
                    if bs == 3: put_flags(w, fl, 2, o)
                    if fl[1]:
                        g = r.randint(0, 3); w.put(g, 2)
                        if g == 0: st['gain'] = 0.0
                        elif g == 1: st['gain'] = -1000.0
                        elif g == 2: v = r.randint(0, 63); w.put(v, 6); st['gain'] = float(15 - v if v < 15 else 14 - v)
                        else: st['gain'] = prev_gain
                    if fl[0]:
                        if r.random() < 0.5: w.put(1, 1); st['prio'] = 1.0
                        else: w.put(0, 1); v = r.randint(0, 31); w.put(v, 5); st['prio'] = v / 32
                rs = 0 if not_active else (0 if j < nbed_isf else (1 if b == 0 else r.randint(0, 3)))
                if not not_active and j >= nbed_isf and b != 0: w.put(rs, 2)
                if rs == 0: def_render(st)
                elif rs in (1, 3): s.render_info(w, st, b, rs)
                if r.random() < 0.2: w.put(1, 1); n = r.randint(0, 2); w.put(n, 4); w.put(0, (n + 1) * 8)
                else: w.put(0, 1)
                blocks[b][j] = dict(st)
            s.cur[j] = st
        return dict(so=so, nblk=nblk, offs=offs, ramps=ramps, blocks=blocks)

    def render_info(s, w, st, b, rs):
        r = s.rng; o = s.opts
        fl = {i: 1 for i in range(4)} if rs == 1 else {i: r.randint(0, 1) for i in range(4)}
        t31 = bool(o & 2)
        ipos, izone, isize, iscr = (3, 2, 1, 0) if t31 else (0, 1, 2, 3)
        if rs == 3: put_flags(w, fl, 4, o)
        if fl[ipos]:
            diff = b != 0 and r.random() < 0.5
            if b != 0: w.put(int(diff), 1)
            if diff:
                for key, lo, hi in (('xb', 0, 62), ('yb', 0, 62), ('zb', -15, 15)):
                    d = r.randint(-4, 3); w.put(d & 7, 3); st[key] = max(lo, min(hi, st[key] + d))
            else:
                st['xb'] = r.randint(0, 63); st['yb'] = r.randint(0, 63); zs = r.randint(0, 1); zb = r.randint(0, 15)
                w.put(st['xb'], 6); w.put(st['yb'], 6); w.put(zs, 1); w.put(zb, 4); st['zb'] = zb if zs else -zb
            ds = r.random() < 0.3; w.put(ds, 1); st['dist'] = int(ds)
            if ds:
                if r.random() < 0.3: w.put(1, 1); st['df'] = 1e9
                else: w.put(0, 1); k = r.randint(0, 15); w.put(k, 4); st['df'] = DIST[k]
        if fl[izone]:
            st['zone'] = r.randint(0, 5); st['elev'] = r.randint(0, 1); w.put(st['zone'], 3); w.put(st['elev'], 1)
        if fl[isize]:
            k = r.randint(0, 2); w.put(k, 2)
            if k == 0: st['w'] = st['d'] = st['h'] = 0.0
            elif k == 1: v = r.randint(0, 31); w.put(v, 5); st['w'] = st['d'] = st['h'] = v / 31
            else:
                a, bb, c = (r.randint(0, 31) for _ in range(3)); w.put(a, 5); w.put(bb, 5); w.put(c, 5)
                st['w'], st['d'], st['h'] = a / 31, bb / 31, c / 31
        if fl[iscr]:
            sr = r.randint(0, 1); w.put(sr, 1); st['scr'] = sr
            if sr: a = r.randint(0, 7); k = r.randint(0, 3); w.put(a, 3); w.put(k, 2); st['sf'] = (a + 1) / 8; st['dpf'] = DEPTH[k]
            else: st['sf'] = 0.0
        st['snap'] = r.randint(0, 1); w.put(st['snap'], 1)

    def dump(s, info):
        def pos(v, d): return min(1.0, v / d)
        L = [f"oamd count={s.count} dyn_only={int(s.dyn_only)} lfe={s.lfe} beds={','.join(s.bed_labels) or '-'} "
             f"isf={s.nisf} dynamic={s.ndyn} consistent=1 exact=1",
             f"oamd_t so={info['so']} blocks={info['nblk']} off={','.join(map(str, info['offs']))} ramp={','.join(map(str, info['ramps']))}"]
        for b in range(info['nblk']):
            for j in range(s.count):
                o = info['blocks'][b][j]
                L.append(f"oamd_o {b} {j} a={o['active']} g={o['gain']:.1f} p={o['prio']:.4f} x={pos(o['xb'], 62):.4f} "
                         f"y={pos(o['yb'], 62):.4f} z={o['zb'] / 15:.4f} d={o['dist']}:{o['df']:.1f} size={o['w']:.4f},{o['d']:.4f},{o['h']:.4f} "
                         f"zone={o['zone']}:{o['elev']} scr={o['scr']}:{o['sf']:.3f}:{o['dpf']:.2f} snap={o['snap']}")
        return L

# ------------------------------------------------------------------------------------------------- EMDF + frames
def emdf_container(payloads, rng, codecdata='spec'):
    """payloads: list of (id, bytes). Returns the container bytes (sync word included)."""
    w = BitWriter()
    w.put(0, 2); w.put(rng.randint(0, 6), 3)                         # emdf_version 0, key_id
    for pid, data in payloads:
        w.put(pid, 5)
        sampleoff = rng.random() < 0.3
        w.put(sampleoff, 1)
        if sampleoff: w.put(rng.randint(0, 2047), 11); w.put(0, 1)
        w.put(0, 1)                                                    # duratione = 0 (table 56)
        w.put(1, 1); w.vbits(1, 2)                                     # groupide = 1, groupid (same for both)
        w.put(1, 1)                                                    # codecdatae = 1 (table 56)
        if codecdata == 'spec': w.put(0, 8)
        else: w.vbits(0, 8)
        w.put(0, 1)                                                    # discard_unknown_payload = 0
        if not sampleoff:
            w.put(1, 1); w.put(0, 2)                                   # payload_frame_aligned, duplicates
        w.put(0, 7)                                                    # priority, proc_allowed
        w.vbits(len(data), 8)
        for byte in data: w.put(byte, 8)
    w.put(0, 5)                                                        # end of payloads
    w.put(1, 2); w.put(0, 2); w.put(rng.getrandbits(8), 8)             # protection: 8 primary bits, no secondary
    w.align()
    body = w.tobytes()
    return bytes([0x58, 0x38, len(body) >> 8, len(body) & 255]) + body

def eac3_frame(rng, container, size_words=None):
    """Independent E-AC-3 syncframe (48 kHz, 6 blocks, 3/2+LFE, bsid 16) with random payload and the container
    inserted at a random BIT position. Only the header fields read by the frame walkers are meaningful."""
    need = 16 + (len(container) if container else 0)
    nbytes = max(size_words * 2 if size_words else 0, need + rng.randint(8, 200)); nbytes += nbytes & 1
    w = BitWriter()
    w.put(0x0B77, 16); w.put(0, 2); w.put(0, 3); w.put(nbytes // 2 - 1, 11)
    w.put(0, 2); w.put(3, 2); w.put(7, 3); w.put(1, 1); w.put(16, 5)
    bits = w.bits + [rng.getrandbits(1) for _ in range(nbytes * 8 - len(w.bits))]
    if container:
        cb = [int(c) for byte in container for c in f'{byte:08b}']
        start = rng.randint(64, nbytes * 8 - len(cb))
        bits[start:start + len(cb)] = cb
    return BitWriter.tobytes(type('W', (), {'bits': bits})())

def gen(args):
    rng = random.Random(args.seed)
    ow = OamdWriter(rng, args.oamd_opts)
    out = bytearray(); exp = [f'# generated by joc_ref.py gen --seed {args.seed} --oamd-opts {args.oamd_opts} --codecdata {args.codecdata}']
    seq = 0
    for k in range(args.frames):
        kind = 'ok' if k % 7 else ('none' if k % 14 else 'corrupt')
        if k == 0: kind = 'ok'
        if kind == 'none':
            out += eac3_frame(rng, None); exp.append(f'frame {k} emdf=none'); continue
        j, jb = gen_joc(rng, seq); seq = seq % 1023 + 1
        saved = copy.deepcopy(ow.cur)
        info, ob = ow.frame()
        if kind == 'corrupt': ow.cur = saved          # the decoder rejects this container: its state must not move
        c = emdf_container([(11, ob), (14, jb)] if rng.random() < 0.5 else [(14, jb), (11, ob)], rng, args.codecdata)
        if kind == 'corrupt':
            c = bytearray(c); c[3] ^= 0x01                              # wrong container length: must be rejected
            out += eac3_frame(rng, bytes(c)); exp.append(f'frame {k} emdf=none'); continue
        out += eac3_frame(rng, c)
        exp.append(f'frame {k} emdf=ok codecdata={1 if args.codecdata == "varbits" else 0}')
        exp += joc_dump(j)
        exp += ow.dump(info)
    open(args.out, 'wb').write(out)
    open(args.expected, 'w', newline='\n').write('\n'.join(exp) + '\n')
    print(f'{args.frames} frames, {len(out)} bytes -> {args.out}; expected dump -> {args.expected}')

def selftest():
    ok = True
    for k, t in HUFF.items():
        c = _CODES[k]; n = len(t) + 1
        kraft = sum(2.0 ** -len(v) for v in c.values())
        good = sorted(c) == list(range(n)) and abs(kraft - 1) < 1e-12
        ok &= good
        print(f'huffman {k:22s} symbols={n:3d} complete={good} maxlen={max(map(len, c.values()))}')
    t54 = all(max(sb_to_pb(bi, sb) for sb in range(64)) == NUM_BANDS[bi] - 1 and
              all(sb_to_pb(bi, sb) <= sb_to_pb(bi, sb + 1) for sb in range(63)) for bi in range(8))
    ok &= t54 and sb_to_pb(6, 24) == 13
    print(f'table 54: monotonic, covers every band, sb_to_pb(15 bands, 24) = {sb_to_pb(6, 24)} (13 in 6.6.5): {t54}')
    try:
        d, g, snr = qmf_roundtrip_check(-255)
        d2, g2, snr2 = qmf_roundtrip_check(-129)
        print(f'QMF corrected synthesis (2j-255): delay {d}, gain {g:.6f}, SNR {snr:.1f} dB')
        print(f'QMF synthesis as printed (2j-129): delay {d2}, gain {g2:.4f}, SNR {snr2:.1f} dB  (does not reconstruct)')
        ok &= d == 577 and abs(g - 1) < 1e-4 and snr > 75
    except ImportError:
        print('QMF check skipped (numpy not installed)')
    print('SELFTEST', 'PASS' if ok else 'FAIL')
    return ok

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('selftest')
    g = sub.add_parser('gen'); g.add_argument('out'); g.add_argument('expected')
    g.add_argument('--frames', type=int, default=60); g.add_argument('--seed', type=int, default=1)
    g.add_argument('--oamd-opts', type=int, default=0); g.add_argument('--codecdata', choices=['spec', 'varbits'], default='spec')
    a = ap.parse_args()
    if a.cmd == 'selftest': sys.exit(0 if selftest() else 1)
    gen(a)

if __name__ == '__main__':
    main()
