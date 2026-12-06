#!/usr/bin/env python3
"""
Synthetic E-AC-3 stream generator used to exercise decoder features that common encoders
(ffmpeg) never produce: AHT (VQ + GAQ), spectral extension (SPX) and block switching.
Frames are mono, 48 kHz, 6 blocks, random but valid syntax; an independent decoder (ffmpeg)
decodes the same bytes, so decoder output can be compared exactly.
Band/psd/mask/bap tables are read from src/libeac3/eac3_tables.h (generated from FFmpeg).
Usage: gen_eac3.py out.eac3 --aht 1 --spx 0 --blksw 1 --frames 40 --seed 1 [--chanmap 0x0100]
"""
import re, sys, random, argparse, os

HERE = os.path.dirname(os.path.abspath(__file__))
TAB = open(os.path.join(HERE, '..', '..', 'src', 'libeac3', 'eac3_tables.h')).read()

def table(name):
    m = re.search(r'\b' + re.escape(name) + r'[^=]*=\s*\{', TAB)
    i = m.end() - 1; d = 0; j = i
    while True:
        if TAB[j] == '{': d += 1
        elif TAB[j] == '}':
            d -= 1
            if d == 0: break
        j += 1
    body = TAB[i:j + 1]
    body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)
    nums = re.findall(r'-?\d+\.\d+f?|-?0x[0-9a-fA-F]+|-?\d+', body)
    return [int(x, 0) if re.fullmatch(r'-?(0x[0-9a-fA-F]+|\d+)', x) else float(x.rstrip('f')) for x in nums]

BAND_START = table('eac3_ac3_band_start_tab')
BIN_TO_BAND = table('eac3_ac3_bin_to_band_tab')
LOG_ADD = table('ac3_log_add_tab')
_h = table('ac3_hearing_threshold_tab'); HEAR = [_h[i * 3:i * 3 + 3] for i in range(50)]
BAP_TAB = table('eac3_ac3_bap_tab'); HEBAP_TAB = table('eac3_hebap_tab')
BITS_VS_HEBAP = table('eac3_bits_vs_hebap')
SLOW_DECAY = table('eac3_ac3_slow_decay_tab'); FAST_DECAY = table('eac3_ac3_fast_decay_tab')
SLOW_GAIN = table('eac3_ac3_slow_gain_tab'); DB_PER_BIT = table('eac3_ac3_db_per_bit_tab')
FLOOR = table('eac3_ac3_floor_tab'); FAST_GAIN = table('eac3_ac3_fast_gain_tab')
# floor table has 0xf800 which is a negative int16
FLOOR = [v - 65536 if v >= 32768 else v for v in FLOOR]

class BitWriter:
    def __init__(self): self.bits = []
    def put(self, v, n):
        for i in range(n - 1, -1, -1): self.bits.append((v >> i) & 1)
    def puts(self, v, n): self.put(v & ((1 << n) - 1), n)
    def bytes(self, size):
        b = self.bits + [0] * (size * 8 - len(self.bits))
        assert len(b) == size * 8, "frame overflow"
        out = bytearray()
        for i in range(0, len(b), 8):
            x = 0
            for k in range(8): x = (x << 1) | b[i + k]
            out.append(x)
        return bytes(out)

def calc_lowcomp1(a, b0, b1, c):
    if b0 + 256 == b1: return c
    if b0 > b1: return max(a - 64, 0)
    return a

def calc_lowcomp(a, b0, b1, b):
    if b < 7: return calc_lowcomp1(a, b0, b1, 384)
    if b < 20: return calc_lowcomp1(a, b0, b1, 320)
    return max(a - 128, 0)

def psd_bandpsd(exp, start, end):
    psd = [0] * 256; band_psd = [0] * 50
    for b in range(start, end): psd[b] = 3072 - (exp[b] << 7)
    b = start
    while b < min(end, 28): band_psd[b] = psd[b]; b += 1
    if b >= end: return psd, band_psd
    band = BIN_TO_BAND[b]
    while True:
        v = psd[b]; b += 1
        be = min(BAND_START[band + 1], end)
        while b < be:
            mx = max(v, psd[b]); adr = min(mx - ((v + psd[b] + 1) >> 1), 255)
            v = mx + LOG_ADD[adr]; b += 1
        band_psd[band] = v; band += 1
        if not (end > BAND_START[band]): break
    return psd, band_psd

def calc_mask(band_psd, start, end, fast_gain, slow_gain, slow_decay, fast_decay, db_per_bit, sr_code=0):
    excite = [0] * 50; mask = [0] * 50
    bs = BIN_TO_BAND[start]; be = BIN_TO_BAND[end - 1] + 1
    assert bs == 0
    lowcomp = 0
    lowcomp = calc_lowcomp1(lowcomp, band_psd[0], band_psd[1], 384); excite[0] = band_psd[0] - fast_gain - lowcomp
    lowcomp = calc_lowcomp1(lowcomp, band_psd[1], band_psd[2], 384); excite[1] = band_psd[1] - fast_gain - lowcomp
    begin = 7
    fastleak = slowleak = 0
    for band in range(2, 7):
        lowcomp = calc_lowcomp1(lowcomp, band_psd[band], band_psd[band + 1], 384)
        fastleak = band_psd[band] - fast_gain; slowleak = band_psd[band] - slow_gain
        excite[band] = fastleak - lowcomp
        if band_psd[band] <= band_psd[band + 1]: begin = band + 1; break
    end1 = min(be, 22)
    for band in range(begin, end1):
        lowcomp = calc_lowcomp(lowcomp, band_psd[band], band_psd[band + 1], band)
        fastleak = max(fastleak - fast_decay, band_psd[band] - fast_gain)
        slowleak = max(slowleak - slow_decay, band_psd[band] - slow_gain)
        excite[band] = max(fastleak - lowcomp, slowleak)
    for band in range(22, be):
        fastleak = max(fastleak - fast_decay, band_psd[band] - fast_gain)
        slowleak = max(slowleak - slow_decay, band_psd[band] - slow_gain)
        excite[band] = max(fastleak, slowleak)
    for band in range(bs, be):
        tmp = db_per_bit - band_psd[band]
        if tmp > 0: excite[band] += tmp >> 2
        mask[band] = max(HEAR[band][sr_code], excite[band])
    return mask

def calc_bap(mask, psd, start, end, snr_offset, floor, bap_tab):
    bap = [0] * 256
    if snr_offset == -960: return bap
    b = start
    while b < min(end, 28):
        m = (max(mask[b] - snr_offset - floor, 0) & 0x1FE0) + floor
        addr = max(0, min((psd[b] - m) >> 5, 63)); bap[b] = bap_tab[addr]; b += 1
    if b >= end: return bap
    band = BIN_TO_BAND[b]
    while True:
        m = (max(mask[band] - snr_offset - floor, 0) & 0x1FE0) + floor
        band += 1; be = min(BAND_START[band], end)
        while b < be:
            addr = max(0, min((psd[b] - m) >> 5, 63)); bap[b] = bap_tab[addr]; b += 1
        if not (end > be): break
    return bap

QUANT_BITS = [0, 3, 5, 7, 11, 15, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16]   # levels for 1..5, bits for 6..15

def crc16(data, poly=0x8005):
    crc = 0
    for x in data:
        crc ^= x << 8
        for _ in range(8):
            crc = ((crc << 1) ^ poly) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc

def make_frame(rng, aht, spx, blksw, snr, bwcod, first_frame, chanmap=0):
    """returns bytes of one mono 6-block frame; chanmap != 0 makes it a dependent substream (strmtyp 1)"""
    dep = bool(chanmap)
    w = BitWriter()
    # ---- audfrm ----
    w.put(0, 1)                      # expstre = 0 -> LUT strategy
    w.put(1 if aht else 0, 1)        # ahte
    w.put(0, 2)                      # snroffststr
    w.put(0, 1)                      # transproce
    w.put(1 if blksw else 0, 1)      # blkswe
    w.put(1, 1)                      # dithflage
    w.put(0, 1)                      # bamode (default bit allocation)
    w.put(0, 1)                      # frmfgaincode
    w.put(0, 1)                      # dbaflde
    w.put(0, 1)                      # skipflde
    w.put(0, 1)                      # spxattene
    w.put(0, 5)                      # frmchexpstr: block 0 = D15, others reuse
    if not dep: w.put(0, 5)          # convexpstr (6-block independent frame only)
    use_aht = bool(aht)
    if aht: w.put(1, 1)              # chahtinu
    csn = 15 + (snr >> 4); fsn = snr & 15
    w.put(csn, 6); w.put(fsn, 4)     # frame snr offset
    w.put(0, 1)                      # blkstrtinfoe
    snr_offset = ((csn - 15) << 4 | 0)
    snr_offset = (((csn - 15) << 4) + fsn) << 2
    # ---- generate exponents (D15) ----
    if spx:
        # spxstrtf=2 -> dst_start=49 ; spxbegf=2 -> start_subband 4 -> src_start = 73 ; spxendf=4 -> end_subband 9 -> 133
        spxstrtf, spxbegf, spxendf = 1, 2, 4
        dst_start = spxstrtf * 12 + 25
        sb = spxbegf + 2; sb = sb + (sb - 7) if sb > 7 else sb
        eb = spxendf + 5; eb = eb + (eb - 7) if eb > 7 else eb
        src_start = sb * 12 + 25; dst_end = eb * 12 + 25
        end = src_start
        band_struct = [0] * (eb - sb - 1)
        for i in range(len(band_struct)): band_struct[i] = rng.randint(0, 1)
        full_struct = [0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1]
        # decode_band_structure semantic: band_struct += start_subband+1 ; blk0 uses default then overwritten by ours
        bs = full_struct[:]
        for i in range(len(band_struct)): bs[sb + 1 + i] = band_struct[i]
        nsub = eb - sb; sizes = [12]; bnd = 0
        for sub in range(1, nsub):
            if bs[sb + 1 + sub - 1]: sizes[bnd] += 12
            else: sizes.append(12); bnd += 1
        nbands = len(sizes)
    else:
        end = bwcod * 3 + 73
    ngrps = (end + 3 - 4) // 3
    exps = [0] * 300
    absexp = rng.randint(2, 15)
    cur = absexp; deltas = []
    for g in range(ngrps):
        ds = []
        for k in range(3):
            d = rng.choice([0, 1, 2, 2, 2, 3, 4])           # delta-2 in -2..2
            nxt = cur + d - 2
            if nxt < 0 or nxt > 24: d = 2; nxt = cur
            cur = nxt; ds.append(d)
        deltas.append(ds)
    ex = [0] * 300
    ex[0] = absexp; cur = absexp; j = 1
    for ds in deltas:
        for d in ds:
            cur += d - 2; ex[j] = cur; j += 1
    # ex[k] is the exponent of mantissa bin k-1... FFmpeg: dexps[0]=absexp holds bin 0 ; groups from bin 1
    # same layout as decoder: dexps[ch][0] = absexp, then dexps[1..] from groups (group_size 3 repeated)
    dex = [0] * 300
    dex[0] = absexp
    jj = 1
    for ds in deltas:
        for d in ds:
            pass
    # rebuild with D15 expansion (1 bin per delta)
    dex = [0] * 300; dex[0] = absexp; cur = absexp; idx = 1
    for ds in deltas:
        for d in ds:
            cur += d - 2; dex[idx] = cur; idx += 1
    # bit allocation
    psd, band_psd = psd_bandpsd(dex, 0, end)
    mask = calc_mask(band_psd, 0, end, FAST_GAIN[4], SLOW_GAIN[1], SLOW_DECAY[2], FAST_DECAY[1], DB_PER_BIT[2])
    bap = calc_bap(mask, psd, 0, end, snr_offset, FLOOR[7], HEBAP_TAB if use_aht else BAP_TAB)

    block_data = []
    aht_written = False
    for blk in range(6):
        if blksw: w.put(rng.randint(0, 1), 1)     # blksw[1]
        w.put(0 if dep else 1, 1)                  # dithflag (dependent test frames: dither off, the noise sequence differs between decoders)
        w.put(0, 1)                                # dynrnge
        if blk == 0:
            w.put(1 if spx else 0, 1)              # spxinu
            if spx:
                w.put(spxstrtf, 2); w.put(spxbegf, 3); w.put(spxendf, 3)
                w.put(1, 1)                        # spxbndstrce
                for b in band_struct: w.put(b, 1)
        else:
            w.put(0, 1)                            # spxstre = 0 (keep)
        if spx:
            # spx coordinates: new in block 0 (first), optional later
            first = (blk == 0)
            if not first: w.put(1 if rng.random() < 0.3 else 0, 1)
            if first or w.bits[-1]:
                w.put(rng.randint(0, 31), 5)       # spxblnd
                w.put(rng.randint(0, 3), 2)        # mspxcod
                for b in range(nbands):
                    w.put(rng.randint(0, 14), 4); w.put(rng.randint(0, 3), 2)
        # acmod=1: no coupling strategy, no rematrix
        if blk == 0:
            if not spx: w.put(bwcod, 6)            # chbwcod
            w.put(absexp >> 0 if False else absexp, 4)    # exps[0] (4 bit, shift 0 for fbw)
            for ds in deltas: w.put(ds[0] * 25 + ds[1] * 5 + ds[2], 7)
            w.put(0, 2)                            # gainrng
        # bamode=0 -> no baie ; snroffste handled in audfrm ; frmfgaincode=0
        if not dep: w.put(0, 1)                    # convsnroffste (independent frames only)
        # mantissas
        if use_aht:
            if blk == 0:
                gaq_mode = rng.randint(0, 3); w.put(gaq_mode, 2)
                end_bap = 12 if gaq_mode < 2 else 17
                gains = []
                if gaq_mode in (1, 2):
                    for b in range(0, end):
                        if 7 < bap[b] < end_bap:
                            g = rng.randint(0, 1); w.put(g, 1); gains.append(g << (gaq_mode - 1))
                elif gaq_mode == 3:
                    cnt = 0; grp = []
                    for b in range(0, end):
                        if 7 < bap[b] < 17:
                            grp.append(rng.randint(0, 2)); cnt += 1
                            if cnt == 3:
                                w.put(grp[0] * 9 + grp[1] * 3 + grp[2], 5); gains += grp; grp = []; cnt = 0
                    if grp:
                        # decoder reads a full group of 3 only when starting one (gc==2 logic): pad group
                        while len(grp) < 3: grp.append(0)
                        w.put(grp[0] * 9 + grp[1] * 3 + grp[2], 5)
                        # the decoder consumed gains for bins as they appear; extra entries harmless
                        gains += grp
                gs = 0
                for b in range(0, end):
                    h = bap[b]; bits = BITS_VS_HEBAP[h]
                    if h == 0: continue
                    if h < 8: w.put(rng.randrange(1 << bits), bits); continue
                    if gaq_mode != 0 and h < end_bap: lg = gains[gs]; gs += 1
                    else: lg = 0
                    gbits = bits - lg
                    for k in range(6):
                        v = rng.randrange(-(1 << (gbits - 1)), 1 << (gbits - 1))
                        w.puts(v, gbits)
                        if lg and v == -(1 << (gbits - 1)):
                            mbits = bits - (2 - lg)
                            w.puts(rng.randrange(-(1 << (mbits - 1)), 1 << (mbits - 1)), mbits)
        else:
            pend1 = pend2 = pend4 = 0
            for b in range(0, end):
                p = bap[b]
                if p == 0: continue
                if p == 1:
                    if pend1 == 0:
                        w.put(rng.randrange(27), 5); pend1 = 2
                    else: pend1 -= 1
                elif p == 2:
                    if pend2 == 0:
                        w.put(rng.randrange(125), 7); pend2 = 2
                    else: pend2 -= 1
                elif p == 3: w.put(rng.randrange(7), 3)
                elif p == 4:
                    if pend4 == 0:
                        w.put(rng.randrange(121), 7); pend4 = 1
                    else: pend4 -= 1
                elif p == 5: w.put(rng.randrange(15), 4)
                else:
                    nb = QUANT_BITS[p]; w.puts(rng.randrange(-(1 << (nb - 1)), 1 << (nb - 1)), nb)
    # ---- BSI is written before audfrm: assemble header ----
    body = w.bits
    hw = BitWriter()
    # sync + BSI (without frmsiz yet)
    total_bits_body = len(body)
    bsi = BitWriter()
    bsi.put(27, 5); bsi.put(0, 1)       # dialnorm, compre
    if dep: bsi.put(1, 1); bsi.put(chanmap, 16)     # chanmape, chanmap (dependent substream)
    bsi.put(0, 1)                       # mixmdate
    bsi.put(0, 1)                       # infomdate
    bsi.put(0, 1)                       # addbsie
    fixed_bits = 16 + 2 + 3 + 11 + 2 + 2 + 3 + 1 + 5 + len(bsi.bits)
    total = fixed_bits + total_bits_body
    words = (total + 15) // 16 + 1
    hw.put(0x0B77, 16); hw.put(1 if dep else 0, 2); hw.put(0, 3); hw.put(words - 1, 11)
    hw.put(0, 2); hw.put(3, 2); hw.put(1, 3); hw.put(0, 1); hw.put(16, 5)
    hw.bits += bsi.bits + body
    b = bytearray(hw.bytes(words * 2))
    c = crc16(b[2:-2])                  # frame CRC (zero residual over bytes 2..end), like a real stream
    b[-2], b[-1] = c >> 8, c & 255
    return bytes(b)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out'); ap.add_argument('--aht', type=int, default=0); ap.add_argument('--spx', type=int, default=0)
    ap.add_argument('--blksw', type=int, default=0); ap.add_argument('--frames', type=int, default=30)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--chanmap', type=lambda x: int(x, 0), default=0, help='make dependent substreams with this chanmap (e.g. 0x0100 = Cs)')
    a = ap.parse_args()
    rng = random.Random(a.seed)
    with open(a.out, 'wb') as f:
        for i in range(a.frames):
            f.write(make_frame(rng, a.aht, a.spx, a.blksw, snr=rng.randint(10, 60), bwcod=rng.randint(20, 55), first_frame=i == 0, chanmap=a.chanmap))

if __name__ == '__main__':
    main()
