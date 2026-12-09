/*-----------------------------------------------------------------------------
    audio_detect.cpp - elementary stream format detection (no decoding)

    Syntax references:
      AC-3 / E-AC-3   ETSI TS 102 366 (sync info, BSI)
      DTS core        ETSI TS 102 114 (core frame header)
      DTS-HD          ETSI TS 102 114 annex (extension substream header, asset descriptor)
      MLP / TrueHD    major sync info and access unit layout as described by the Meridian
                      Lossless Packing / Dolby TrueHD specification and FFmpeg's mlp_parse.c
-----------------------------------------------------------------------------*/
#include "audio_detect.h"
#include "nic_fopen.h"

#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
#include "a52.h"
#include "eac3dec.h"
#include "emdf.h"
#include "joc.h"
#include "oamd.h"
}

namespace {

// --------------------------------------------------------------------------------------------
// helpers
// --------------------------------------------------------------------------------------------
inline unsigned BE16(const uint8_t* p) { return (p[0] << 8) | p[1]; }
inline unsigned LE16(const uint8_t* p) { return p[0] | (p[1] << 8); }
inline uint32_t BE32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
inline int Popcount(unsigned v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

struct Br {                                   // MSB first bit reader with bounds checking
    const uint8_t* d; size_t nb; size_t p; bool err;
    Br(const uint8_t* data, size_t bytes) : d(data), nb(bytes * 8), p(0), err(false) {}
    uint32_t get(int n) {
        if (n <= 0) return 0;
        if (p + n > nb) { err = true; p = nb; return 0; }
        uint32_t v = 0;
        for (int i = 0; i < n; i++) { v = (v << 1) | ((d[p >> 3] >> (7 - (p & 7))) & 1); p++; }
        return v;
    }
    void skip(size_t n) { if (p + n > nb) { err = true; p = nb; } else p += n; }
};

enum FrType { T_AC3 = 1, T_EAC3, T_EAC3DEP, T_DTSCORE, T_EXSS, T_MLP, T_MPA };

// --------------------------------------------------------------------------------------------
// DTS
// --------------------------------------------------------------------------------------------
const int kDtsRates[16] = { 0, 8000, 16000, 32000, 0, 0, 11025, 22050, 44100, 0, 0, 12000, 24000, 48000, 96000, 192000 };
const int kDtsBitrates[32] = { 32000, 56000, 64000, 96000, 112000, 128000, 192000, 224000, 256000, 320000, 384000, 448000,
                               512000, 576000, 640000, 768000, 960000, 1024000, 1152000, 1280000, 1344000, 1408000,
                               1411200, 1472000, 1536000, 1920000, 2048000, 3072000, 3840000, 0, 0, 0 };
const int kDtsAmodeCh[16] = { 1, 2, 2, 2, 2, 3, 3, 4, 4, 5, 6, 6, 6, 7, 8, 8 };
const int kDtsPcmBits[8] = { 16, 16, 20, 20, 0, 24, 24, 0 };

enum { EXSS_CORE = 0x010, EXSS_XBR = 0x020, EXSS_XXCH = 0x040, EXSS_X96 = 0x080, EXSS_LBR = 0x100, EXSS_XLL = 0x200 };

struct DtsCore { int sr = 0, ch = 0, lfe = 0, bits = 0, br = 0; int extType = -1; bool extPresent = false; };
struct ExssAsset {
    bool statics = false;
    int extMask = 0, codingMode = 0, bits = 0, sr = 0, nch = 0, spkr = 0, nassets = 1;
};

// Core frame; returns the frame size or 0. 16 bit big / little endian words are recognised here.
size_t ParseDtsCore(const uint8_t* b, size_t avail, DtsCore& c) {
    if (avail < 16) return 0;
    uint8_t t[16];
    if (b[0] == 0x7F && b[1] == 0xFE && b[2] == 0x80 && b[3] == 0x01) memcpy(t, b, 16);
    else if (b[0] == 0xFE && b[1] == 0x7F && b[2] == 0x01 && b[3] == 0x80)
        for (int i = 0; i < 16; i += 2) { t[i] = b[i + 1]; t[i + 1] = b[i]; }
    else return 0;
    Br g(t, 16); g.skip(32);
    g.get(1); g.get(5); g.get(1);                                  // frame type, deficit samples, crc present
    int nblks = (int)g.get(7) + 1;
    size_t fsize = g.get(14) + 1;
    int amode = (int)g.get(6), sfreq = (int)g.get(4), rate = (int)g.get(5);
    g.get(1); g.get(1); g.get(1); g.get(1); g.get(1);              // reserved, drc, timestamp, aux, hdcd
    int extType = (int)g.get(3); int extPresent = (int)g.get(1);
    g.get(1);
    int lfe = (int)g.get(2); g.get(1);
    if (g.err) return 0;
    // the pcm resolution code sits behind an optional 16 bit CRC: read it from a longer buffer when needed
    if (nblks & 7) return 0;
    if (fsize < 96 || fsize > 16384) return 0;
    if (amode >= 16 || !kDtsRates[sfreq] || lfe == 3) return 0;
    c.sr = kDtsRates[sfreq]; c.br = kDtsBitrates[rate]; c.ch = kDtsAmodeCh[amode] + (lfe ? 1 : 0); c.lfe = lfe ? 1 : 0;
    c.extType = extType; c.extPresent = extPresent != 0;
    c.bits = 0;
    return fsize;
}

// Extension substream header (DTS-HD). Returns the substream size or 0.
size_t ParseExss(const uint8_t* b, size_t avail, ExssAsset& a) {
    if (avail < 12 || BE32(b) != 0x64582025) return 0;
    Br g(b, avail);
    g.skip(32); g.skip(8);
    int idx = (int)g.get(2); int wide = (int)g.get(1);
    size_t hsize = g.get(8 + 4 * wide) + 1;
    int sizeBits = 16 + 4 * wide;
    size_t total = g.get(sizeBits) + 1;
    if (hsize < 8 || total < hsize || total > (1u << 20) || hsize > avail) return 0;
    bool sfp = g.get(1) != 0;
    int npres = 1, nassets = 1, nmixcfg = 0, nmixch[4] = { 0, 0, 0, 0 };
    bool mixMeta = false;
    auto chsForMask = [](unsigned m) { return Popcount(m) + Popcount(m & 0xAE66); };   // speaker pairs count twice
    if (sfp) {
        g.skip(2 + 3);
        if (g.get(1)) g.skip(36);
        npres = (int)g.get(3) + 1;
        nassets = (int)g.get(3) + 1;
        int masks[8];
        for (int i = 0; i < npres; i++) masks[i] = (int)g.get(idx + 1);
        for (int i = 0; i < npres; i++) g.skip((size_t)Popcount(masks[i]) * 8);
        mixMeta = g.get(1) != 0;
        if (mixMeta) {
            g.skip(2);
            int nb = ((int)g.get(2) + 1) << 2;
            nmixcfg = (int)g.get(2) + 1;
            for (int i = 0; i < nmixcfg; i++) nmixch[i] = chsForMask(g.get(nb));
        }
    }
    for (int i = 0; i < nassets; i++) g.skip(sizeBits);            // asset sizes
    if (g.err) return 0;
    a.nassets = nassets;

    // first audio asset descriptor
    size_t descrPos = g.p;
    size_t descrSize = g.get(9) + 1;
    g.get(3);
    bool embStereo = false, emb6 = false;
    if (sfp) {
        a.statics = true;
        if (g.get(1)) g.skip(4);
        if (g.get(1)) g.skip(24);
        if (g.get(1)) g.skip((size_t)(g.get(10) + 1) * 8);
        a.bits = (int)g.get(5) + 1;
        a.sr = kDtsRates[0];
        { static const int ss[16] = { 8000, 16000, 32000, 64000, 128000, 22050, 44100, 88200, 176400, 352800, 12000, 24000,
                                      48000, 96000, 192000, 384000 };
          a.sr = ss[g.get(4)]; }
        a.nch = (int)g.get(8) + 1;
        if (g.get(1)) {                                            // one to one channel to speaker map
            int spkrBits = 0;
            if (a.nch > 2) embStereo = g.get(1) != 0;
            if (a.nch > 6) emb6 = g.get(1) != 0;
            if (g.get(1)) { spkrBits = ((int)g.get(2) + 1) << 2; a.spkr = (int)g.get(spkrBits); }
            int nsets = (int)g.get(3);
            if (nsets && !spkrBits) return 0;
            int nsp[8] = { 0 };
            for (int i = 0; i < nsets; i++) nsp[i] = chsForMask(g.get(spkrBits));
            for (int i = 0; i < nsets; i++) {
                int nch = (int)g.get(5) + 1;
                for (int j = 0; j < nsp[i]; j++) { int m = (int)g.get(nch); g.skip((size_t)Popcount(m) * 5); }
            }
        } else g.get(3);                                           // representation type
    }
    bool drc = g.get(1) != 0;
    if (drc) g.skip(8);
    if (g.get(1)) g.skip(5);
    if (drc && embStereo) g.skip(8);
    if (mixMeta && g.get(1)) {
        g.skip(1 + 6);
        if (g.get(2) == 3) g.skip(8); else g.skip(3);
        if (g.get(1)) { for (int i = 0; i < nmixcfg; i++) g.skip((size_t)6 * nmixch[i]); }
        else g.skip((size_t)6 * nmixcfg);
        int ndm = a.nch + (emb6 ? 6 : 0) + (embStereo ? 2 : 0);
        for (int i = 0; i < nmixcfg; i++) {
            if (!nmixch[i]) return 0;
            for (int j = 0; j < ndm; j++) { int m = (int)g.get(nmixch[i]); g.skip((size_t)Popcount(m) * 6); }
        }
    }
    a.codingMode = (int)g.get(2);
    switch (a.codingMode) {
    case 0: a.extMask = (int)g.get(12); break;
    case 1: a.extMask = EXSS_XLL; break;
    case 2: a.extMask = EXSS_LBR; break;
    default: a.extMask = 0; break;
    }
    if (g.err || descrPos + descrSize * 8 > hsize * 8) return 0;
    return total;
}

// --------------------------------------------------------------------------------------------
// MLP / TrueHD
// --------------------------------------------------------------------------------------------
const uint8_t kMlpCh[32] = { 1, 2, 3, 4, 3, 4, 5, 3, 4, 5, 4, 5, 6, 4, 5, 4, 5, 6, 5, 5, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
// TrueHD channel assignment bits: LR C LFE LsRs LRvh LRc LRrs Cs Ts LRsd LRw Cvh LFE2
const uint8_t kThdCnt[13] = { 2, 1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 1, 1 };

int ThdChannels(unsigned mask) { int n = 0; for (int i = 0; i < 13; i++) if (mask >> i & 1) n += kThdCnt[i]; return n; }
int ThdLfe(unsigned mask) { return ((mask >> 2) & 1) + ((mask >> 12) & 1); }
int MlpRate(int in) { return in == 0xF ? 0 : (in & 8 ? 44100 : 48000) << (in & 7); }

uint16_t MlpCrc(const uint8_t* b, size_t n) {          // CRC-16, polynomial 0x002D, MSB first, initial value 0
    uint32_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint32_t)b[i] << 8;
        for (int k = 0; k < 8; k++) crc = (crc & 0x8000) ? ((crc << 1) ^ 0x002D) : (crc << 1);
    }
    return (uint16_t)crc;
}

struct MlpInfo {
    bool major = false;
    int type = 0;                 // 0xBA TrueHD, 0xBB MLP
    int sr = 0, bits = 0, ausize = 0, ts = 0, ratebits = 0;
    unsigned arr1 = 0, arr2 = 0;  // TrueHD: 5 bit and 13 bit channel assignment, MLP: arr1 = arrangement index
    int ch1 = 0, ch2 = 0, lfe2 = 0;
    int nsub = 0, subinfo = 0, peak = 0;
};

// Access unit at b. Returns its length in bytes, 0 if it is not a plausible access unit.
size_t ParseMlp(const uint8_t* b, size_t avail, MlpInfo& m, bool requireMajor) {
    if (avail < 8) return 0;
    size_t len = (size_t)(BE16(b) & 0xFFF) * 2;
    if (len < 8) return 0;
    m.ts = (int)BE16(b + 2);
    bool major = b[4] == 0xF8 && b[5] == 0x72 && b[6] == 0x6F && (b[7] == 0xBA || b[7] == 0xBB);
    if (requireMajor && !major) return 0;
    if (!major) return len;
    const uint8_t* s = b + 4; size_t sa = avail - 4;
    size_t hs = 28;
    if (sa < 28) return 0;
    if (s[3] == 0xBA && (s[25] & 1)) { int ext = s[26] >> 4; hs += 2 + (size_t)ext * 2; }
    if (sa < hs || len < hs + 4) return 0;
    if ((uint16_t)(MlpCrc(s, hs - 4) ^ BE16(s + hs - 4)) != BE16(s + hs - 2)) return 0;
    Br g(s, hs); g.skip(24);
    m.major = true; m.type = (int)g.get(8);
    if (m.type == 0xBB) {
        static const int q[16] = { 16, 20, 24, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        m.bits = q[g.get(4)]; g.get(4);
        m.ratebits = (int)g.get(4); g.get(4);
        m.sr = MlpRate(m.ratebits);
        g.skip(11);
        m.arr1 = g.get(5);
        m.ch1 = kMlpCh[m.arr1]; m.ch2 = 0;
        if (!m.ch1) return 0;
    } else {
        m.bits = 24;
        m.ratebits = (int)g.get(4); m.sr = MlpRate(m.ratebits);
        g.skip(4); g.skip(2); g.skip(2);
        m.arr1 = g.get(5); m.ch1 = ThdChannels(m.arr1);
        g.skip(2);
        m.arr2 = g.get(13); m.ch2 = ThdChannels(m.arr2); m.lfe2 = ThdLfe(m.arr2);
    }
    if (!m.sr) return 0;
    m.ausize = 40 << (m.ratebits & 7);
    g.skip(48); g.skip(1);
    int pk = (int)g.get(15);
    m.peak = (int)(((int64_t)pk * m.sr + 8) >> 4);
    m.nsub = (int)g.get(4);
    g.skip(2); g.skip(2);
    m.subinfo = (int)g.get(8);
    if (g.err || m.nsub < 1 || m.nsub > 4) return 0;
    return len;
}

// --------------------------------------------------------------------------------------------
// frame chain
// --------------------------------------------------------------------------------------------
struct Fr {
    int type = 0; size_t pos = 0, len = 0;
    int sr = 0, ch = 0, lfe = 0, br = 0, strm = 0, subid = 0, blocks = 0, acmod = 0, chanmap = 0;
    DtsCore dc; ExssAsset ex; MlpInfo ml;
};

const int kAc3Ch[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };

// AC-3 / E-AC-3 frame
size_t ParseAc3(const uint8_t* b, size_t avail, Fr& f) {
    if (avail < 8 || b[0] != 0x0B || b[1] != 0x77) return 0;
    eac3_info_t ei;
    int r = eac3_parse_syncinfo(b, (int)avail, &ei);
    if (r > 0) {
        f.type = ei.strmtyp == 1 ? T_EAC3DEP : T_EAC3;
        f.len = (size_t)ei.frame_size; f.sr = ei.sample_rate; f.strm = ei.strmtyp; f.subid = ei.substreamid;
        f.blocks = ei.num_blocks; f.acmod = ei.acmod; f.chanmap = ei.chanmap;
        f.ch = ei.acmod < 8 ? kAc3Ch[ei.acmod] + (ei.lfeon ? 1 : 0) : 0;
        f.lfe = ei.lfeon ? 1 : 0;
        if (ei.strmtyp == 1) f.ch = ei.channels;
        if (f.len < 8) return 0;
        f.br = (int)((int64_t)f.len * 8 * f.sr / (f.blocks * 256));
        return f.len;
    }
    if (r == 0) return 0;
    int flags = 0, sr = 0, br = 0;
    int size = a52_syncinfo((uint8_t*)b, &flags, &sr, &br);
    if (size <= 0) return 0;
    Br g(b + 6, avail - 6);
    int acmod = (int)g.get(3);
    if ((acmod & 1) && acmod != 1) g.skip(2);
    if (acmod & 4) g.skip(2);
    if (acmod == 2) g.skip(2);
    int lfe = (int)g.get(1);
    f.type = T_AC3; f.len = (size_t)size; f.sr = sr; f.br = br; f.lfe = lfe; f.acmod = acmod;
    f.ch = kAc3Ch[acmod] + lfe;
    return f.len;
}


// MPEG audio frame (layer I / II / III of MPEG-1, 2, 2.5)
size_t ParseMpa(const uint8_t* b, size_t avail, Fr& f) {
    if (avail < 4 || b[0] != 0xFF || (b[1] & 0xE0) != 0xE0) return 0;
    int ver = (b[1] >> 3) & 3, layer = (b[1] >> 1) & 3;          // ver: 0 = 2.5, 2 = 2, 3 = 1; layer: 3 = I, 2 = II, 1 = III
    if (ver == 1 || layer == 0) return 0;
    int bri = b[2] >> 4, sri = (b[2] >> 2) & 3, pad = (b[2] >> 1) & 1;
    if (bri == 0 || bri == 15 || sri == 3) return 0;
    static const int br1[3][14] = { { 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448 },
                                    { 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 },
                                    { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 } };
    static const int br2[3][14] = { { 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256 },
                                    { 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 },
                                    { 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } };
    static const int sr1[3] = { 44100, 48000, 32000 };
    int L = 3 - layer;                                               // 0 = I, 1 = II, 2 = III
    int kbps = (ver == 3 ? br1 : br2)[L][bri - 1];
    int sr = sr1[sri] >> (ver == 3 ? 0 : (ver == 2 ? 1 : 2));
    size_t len = L == 0 ? (size_t)(12 * kbps * 1000 / sr + pad) * 4
                        : (size_t)((L == 2 && ver != 3 ? 72 : 144) * kbps * 1000 / sr + pad);
    if (len < 4) return 0;
    f.type = T_MPA; f.len = len; f.sr = sr; f.br = kbps * 1000; f.ch = (b[3] >> 6) == 3 ? 1 : 2; f.blocks = L + 1; f.strm = ver;
    return len;
}

// Next frame at b (whatever the format). prevMlpTs: -1 if no access unit has been seen yet.
bool ParseAny(const uint8_t* b, size_t avail, Fr& f, int prevType, int& mlpTs, int& mlpAu) {
    if (size_t n = ParseAc3(b, avail, f)) { (void)n; return true; }
    if (size_t n = ParseDtsCore(b, avail, f.dc)) { f.type = T_DTSCORE; f.len = n; f.sr = f.dc.sr; f.ch = f.dc.ch; return true; }
    if (size_t n = ParseExss(b, avail, f.ex)) { f.type = T_EXSS; f.len = n; return true; }
    // MLP access unit: a major sync, or a continuation consistent with the running time stamp
    bool haveAu = mlpTs >= 0;
    MlpInfo m;
    if (size_t n = ParseMlp(b, avail, m, !haveAu)) {
        // the 16 bit word after the length is the input timing of the access unit, not a sample counter: it is not checked
        if (m.major) mlpAu = m.ausize;
        f.type = T_MLP; f.len = n; f.ml = m;
        mlpTs = m.ts;
        return true;
    }
    (void)prevType;
    if (size_t n = ParseMpa(b, avail, f)) { (void)n; return true; }
    return false;
}

const size_t kScanLimit = 4u << 20;
const int kMaxFrames = 48;

bool Walk(const uint8_t* d, size_t n, size_t start, std::vector<Fr>& out) {
    out.clear();
    size_t p = start; int mlpTs = -1, mlpAu = 0, prev = 0;
    while (out.size() < (size_t)kMaxFrames && p < n) {
        Fr f; f.pos = p;
        if (!ParseAny(d + p, n - p, f, prev, mlpTs, mlpAu)) break;
        // a DTS core must be followed by another core / extension substream, an AC-3 core by the TrueHD / DD+ data, ...
        out.push_back(f); prev = f.type;
        if (p + f.len >= n) { p = n; break; }
        p += f.len;
    }
    if (out.size() >= 3) return true;
    return !out.empty() && p == n;                  // short stream whose last frame ends exactly at the end of the data
}

bool IsCandidate(const uint8_t* b, size_t avail) {
    if (avail < 8) return false;
    if (b[0] == 0x0B && b[1] == 0x77) return true;
    if (BE32(b) == 0x7FFE8001 || BE32(b) == 0xFE7F0180 || BE32(b) == 0x64582025) return true;
    if (b[4] == 0xF8 && b[5] == 0x72 && b[6] == 0x6F && (b[7] == 0xBA || b[7] == 0xBB)) return true;
    if (b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) return true;
    return false;
}


// E-AC-3 channel locations, in the order of the 16 bit custom channel map (bit 15 = first entry):
// L C R Ls Rs Lc/Rc Lrs/Rrs Cs Ts Lsd/Rsd Lw/Rw Vhl/Vhr Vhc Lts/Rts LFE2 LFE
const int kLocCount[16] = { 1, 1, 1, 1, 1, 2, 2, 1, 1, 2, 2, 2, 1, 2, 1, 1 };

unsigned CoreLocations(int acmod, int lfe) {            // location set of an AC-3 style channel configuration
    static const unsigned m[8] = {
        (1u << 0) | (1u << 2), 1u << 1, (1u << 0) | (1u << 2), (1u << 0) | (1u << 1) | (1u << 2),
        (1u << 0) | (1u << 2) | (1u << 7), (1u << 0) | (1u << 1) | (1u << 2) | (1u << 7),
        (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4), (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) };
    return m[acmod & 7] | (lfe ? 1u << 15 : 0);
}

int LocChannels(unsigned set, int* lfe) {
    int n = 0;
    for (int k = 0; k < 16; k++) if (set >> k & 1) n += kLocCount[k];
    if (lfe) *lfe = (int)((set >> 14) & 1) + (int)((set >> 15) & 1);
    return n;
}

const char* kExtNames[] = { "", "", "", "", "CORE", "XBR", "XXCH", "X96", "LBR", "XLL" };

std::string ExtList(int mask) {
    std::string s;
    for (int b = 4; b <= 9; b++)
        if (mask >> b & 1) { if (!s.empty()) s += '+'; s += kExtNames[b]; }
    return s;
}

void Classify(const std::vector<Fr>& v, NicFormatInfo& o) {
    const Fr* mlp = nullptr; const Fr* ac3 = nullptr; const Fr* eac3 = nullptr; const Fr* dep = nullptr;
    const Fr* core = nullptr; const Fr* mpa = nullptr; bool anyExss = false; int mask = 0; const Fr* exs = nullptr;
    for (const Fr& f : v) {
        switch (f.type) {
        case T_MLP: if (!mlp || (f.ml.major && !mlp->ml.major)) mlp = &f; break;
        case T_AC3: if (!ac3) ac3 = &f; break;
        case T_EAC3: if (!eac3) eac3 = &f; break;
        case T_EAC3DEP: if (!dep) dep = &f; break;
        case T_DTSCORE: if (!core) core = &f; break;
        case T_MPA: if (!mpa) mpa = &f; break;
        case T_EXSS: anyExss = true; mask |= f.ex.extMask; if (f.ex.statics && !exs) exs = &f; break;
        }
    }
    o.frames = (int)v.size();
    if (mlp) {
        const MlpInfo& m = mlp->ml;
        bool thd = m.type == 0xBA;
        o.format = thd ? NIC_FMT_TRUEHD : NIC_FMT_MLP;
        o.codec = thd ? "truehd" : "mlp";
        o.name = thd ? "Dolby TrueHD" : "MLP (Meridian Lossless Packing)";
        o.samplerate = m.sr; o.bits = m.bits; o.bitrate = m.peak;
        if (thd) {
            o.channels = m.ch2 ? m.ch2 : m.ch1;
            o.lfe = m.ch2 ? m.lfe2 : ThdLfe(m.arr1);
            o.core_channels = m.ch1;
            o.atmos = m.nsub == 4 && (m.subinfo >> 7) == 1;
            char t[64]; snprintf(t, sizeof t, "%dch%s%dch", m.ch1, m.ch2 ? "+" : "", m.ch2);
            o.ext = (m.ch2 && m.ch2 != m.ch1) ? t : "";
            if (o.atmos) { o.name = "Dolby TrueHD + Atmos"; o.ext += o.ext.empty() ? "atmos" : "+atmos"; }
        } else {
            o.channels = m.ch1;
            o.lfe = (m.arr1 >= 4 && m.arr1 <= 6) || m.arr1 == 10 || m.arr1 == 11 || m.arr1 == 12 || m.arr1 == 15 || m.arr1 == 16 ||
                    m.arr1 == 17 || m.arr1 == 18 || m.arr1 == 20 ? 1 : 0;
        }
        o.ac3core = ac3 != nullptr;
        return;
    }
    if (core || anyExss) {
        o.core_channels = core ? core->dc.ch : 0; o.core_samplerate = core ? core->dc.sr : 0;
        bool xll = (mask & EXSS_XLL) != 0, lbr = (mask & EXSS_LBR) != 0;
        if (exs) {
            o.channels = exs->ex.nch; o.samplerate = exs->ex.sr; o.bits = exs->ex.bits;
            o.lfe = Popcount(exs->ex.spkr & ((1 << 3) | (1 << 12)));
            if (!exs->ex.spkr && o.channels >= 6) o.lfe = 1;
        } else if (core) {
            o.channels = core->dc.ch; o.samplerate = core->dc.sr; o.lfe = core->dc.lfe;
        }
        if (core) o.bitrate = core->dc.br;
        std::string ext = ExtList(mask);
        if (core && core->dc.extPresent) {
            const char* n = core->dc.extType == 0 ? "XCH" : core->dc.extType == 2 ? "X96" : core->dc.extType == 6 ? "XXCH" : "";
            if (*n && ext.find(n) == std::string::npos) ext += std::string(ext.empty() ? "" : "+") + n;
        }
        o.ext = ext;
        if (anyExss && xll) { o.format = NIC_FMT_DTSHD_MA; o.codec = "dtshd_ma"; o.name = "DTS-HD Master Audio"; }
        else if (anyExss && lbr && !core) { o.format = NIC_FMT_DTSHD_LBR; o.codec = "dtshd_lbr"; o.name = "DTS Express (LBR)"; }
        else if (anyExss) { o.format = NIC_FMT_DTSHD_HRA; o.codec = "dtshd_hra"; o.name = "DTS-HD High Resolution Audio"; }
        else { o.format = NIC_FMT_DTS; o.codec = "dts"; o.name = "DTS"; if (!o.bits) o.bits = 0; }
        return;
    }
    if (eac3 || dep) {
        const Fr* i = eac3 ? eac3 : nullptr;
        o.format = NIC_FMT_EAC3; o.codec = "eac3"; o.name = "Dolby Digital Plus (E-AC-3)";
        const Fr* base = i ? i : ac3;
        if (base) { o.samplerate = base->sr; o.channels = base->ch; o.lfe = base->lfe; o.bitrate = base->br; }
        if (dep) {
            o.dependent = true; o.name = "Dolby Digital Plus (E-AC-3, dependent substream)";
            // channel locations of the core plus those of the dependent substreams (the dependent Ls/Rs replace the core ones)
            unsigned set = base ? CoreLocations(base->acmod, base->lfe) : 0; bool known = base != nullptr;
            for (const Fr& f : v) {
                if (f.type != T_EAC3DEP) continue;
                if (f.chanmap) for (int k = 0; k < 16; k++) { if (f.chanmap >> (15 - k) & 1) set |= 1u << k; }
                else known = false;
            }
            if (known) o.channels = LocChannels(set, &o.lfe); else o.channels += dep->ch;
        }
        o.ac3core = !i && ac3;
        return;
    }
    if (mpa) {
        static const char* nm[3] = { "MPEG audio layer I", "MPEG audio layer II", "MPEG audio layer III" };
        int L = mpa->blocks;
        o.format = L == 1 ? NIC_FMT_MP1 : L == 2 ? NIC_FMT_MP2 : NIC_FMT_MP3;
        o.codec = L == 1 ? "mp1" : L == 2 ? "mp2" : "mp3"; o.name = nm[L - 1];
        o.samplerate = mpa->sr; o.channels = mpa->ch; o.bitrate = mpa->br;
        return;
    }
    if (ac3) {
        o.format = NIC_FMT_AC3; o.codec = "ac3"; o.name = "Dolby Digital (AC-3)";
        o.samplerate = ac3->sr; o.channels = ac3->ch; o.lfe = ac3->lfe; o.bitrate = ac3->br;
    }
}


// PCM containers that carry their own header (RaWavSource territory)
bool IsPcmContainer(const uint8_t* b, size_t n) {
    if (n < 12) return false;
    if (!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4)) return true;
    if (!memcmp(b, "RF64", 4) && !memcmp(b + 8, "WAVE", 4)) return true;
    if (!memcmp(b, "FORM", 4) && (!memcmp(b + 8, "AIFF", 4) || !memcmp(b + 8, "AIFC", 4))) return true;
    if (!memcmp(b, ".snd", 4) || !memcmp(b, "caff", 4)) return true;
    static const uint8_t w64[8] = { 'r', 'i', 'f', 'f', 0x2E, 0x91, 0xCF, 0x11 };
    return !memcmp(b, w64, 8);
}

}  // namespace

std::string NicFormatInfo::layout() const {
    if (channels <= 0) return "";
    char t[24]; snprintf(t, sizeof t, "%d.%d", channels - lfe, lfe);
    return t;
}

// Dolby Atmos in E-AC-3: an EMDF container (ETSI TS 102 366 annex H) with a JOC payload (ETSI TS 103 420 clause 6)
// in one of the first access units. The container must parse exactly (see emdf.h), so stray data is not reported.
static void DetectJoc(const uint8_t* data, size_t size, const std::vector<Fr>& v, NicFormatInfo& o) {
    int checked = 0;
    for (const Fr& f : v) {
        if (f.type != T_EAC3 && f.type != T_EAC3DEP && f.type != T_AC3) continue;
        if (++checked > 32) break;
        emdf_container_t c;
        size_t len = f.pos + f.len <= size ? f.len : size - f.pos;   // the last frame of a walk may be truncated
        if (!emdf_find(data + f.pos, len, EMDF_CODECDATA_AUTO, &c)) continue;
        const emdf_payload_t* pj = emdf_payload(&c, EMDF_PAYLOAD_JOC);
        if (!pj) continue;
        joc_frame_t* j = new joc_frame_t;
        int r = joc_parse(data + f.pos, pj->bitpos, pj->size, j);
        if (r == JOC_OK && j->exact) { o.objects = j->num_objects; o.joc_dmx = j->dmx_config; }
        else if (r == JOC_UNSUPPORTED) o.joc_dmx = j->dmx_config;
        delete j;
        if (!o.objects && o.joc_dmx < 0) continue;
        const emdf_payload_t* po = emdf_payload(&c, EMDF_PAYLOAD_OAMD);
        if (po) {
            oamd_t* m = new oamd_t;
            oamd_reset(m);
            for (int opts = 0; opts < 4 && !o.oamd_objects; opts++)      // object_count precedes every open reading
                if (oamd_parse(data + f.pos, po->bitpos, po->size, opts, m)) o.oamd_objects = m->object_count;
            delete m;
        }
        o.atmos = true;
        o.name = "Dolby Digital Plus + Atmos (E-AC-3 JOC)";
        o.ext += o.ext.empty() ? "joc" : "+joc";
        return;
    }
}

bool NicDetectFormat(const uint8_t* data, size_t size, NicFormatInfo& out) {
    out = NicFormatInfo();
    if (size > kScanLimit) size = kScanLimit;
    if (IsPcmContainer(data, size)) {
        out.format = NIC_FMT_WAV; out.codec = "wav"; out.name = "PCM audio container (WAV / AIFF / AU / CAF / W64)"; out.frames = 1;
        return true;
    }
    std::vector<Fr> v;
    for (size_t p = 0; p + 8 <= size; p++) {
        if (!IsCandidate(data + p, size - p)) continue;
        if (!Walk(data, size, p, v)) continue;
        Classify(v, out);
        if (out.format == NIC_FMT_EAC3) DetectJoc(data, size, v, out);
        if (out.format != NIC_FMT_UNKNOWN) return true;
    }
    // 14 bit packed DTS cannot be chained without unpacking: accept its core sync word alone
    for (size_t p = 0; p + 6 <= size; p++) {
        const uint8_t* b = data + p;
        bool be = b[0] == 0x1F && b[1] == 0xFF && b[2] == 0xE8 && b[3] == 0x00 && b[4] == 0x07 && (b[5] & 0xF0) == 0xF0;
        bool le = b[0] == 0xFF && b[1] == 0x1F && b[2] == 0x00 && b[3] == 0xE8 && (b[4] & 0xF0) == 0xF0 && b[5] == 0x07;
        if (be || le) {
            out.format = NIC_FMT_DTS; out.codec = "dts"; out.name = "DTS (14 bit packed)"; out.frames = 1;
            return true;
        }
    }
    return false;
}

bool NicDetectFile(const char* path, NicFormatInfo& out) {
    out = NicFormatInfo();
    FILE* f = NicFopen(path, "rb");
    if (!f) return false;
    std::vector<uint8_t> buf(kScanLimit);
    size_t n = fread(buf.data(), 1, buf.size(), f);
    fclose(f);
    return NicDetectFormat(buf.data(), n, out);
}

std::string NicFormatToString(const NicFormatInfo& f) {
    char t[512];
    snprintf(t, sizeof t,
             "codec=%s;name=%s;channels=%d;layout=%s;samplerate=%d;bits=%d;bitrate=%d;atmos=%d;ac3core=%d;dependent=%d;"
             "ext=%s;core_channels=%d;core_samplerate=%d;frames=%d;objects=%d;joc_dmx=%d;oamd_objects=%d",
             f.codec.empty() ? "unknown" : f.codec.c_str(), f.name.empty() ? "unknown" : f.name.c_str(), f.channels,
             f.layout().c_str(), f.samplerate, f.bits, f.bitrate, f.atmos ? 1 : 0, f.ac3core ? 1 : 0, f.dependent ? 1 : 0,
             f.ext.c_str(), f.core_channels, f.core_samplerate, f.frames, f.objects, f.joc_dmx, f.oamd_objects);
    return t;
}

static std::string HintFor(const NicFormatInfo& f, const char* self) {
    std::string s = " (the file is " + f.name;
    std::string l = f.layout();
    if (!l.empty()) s += ", " + l;
    if (f.samplerate) s += ", " + std::to_string(f.samplerate) + " Hz";
    s += "; ";
    const std::string me = self ? self : "";
    switch (f.format) {
    case NIC_FMT_TRUEHD: case NIC_FMT_MLP: s += me == "mlp" ? "this is a valid TrueHD / MLP stream, the error is elsewhere" : "use NicTrueHDSource or NicSource"; break;
    case NIC_FMT_DTSHD_LBR: s += "NicAudio cannot decode DTS Express (LBR)"; break;
    case NIC_FMT_AC3: s += me == "ac3" ? "this is a valid AC-3 stream, the error is elsewhere" : "use NicAC3Source"; break;
    case NIC_FMT_EAC3: s += me == "eac3" ? "this is a valid E-AC-3 stream, the error is elsewhere" : "use NicEAC3Source"; break;
    case NIC_FMT_WAV: s += "use RaWavSource or NicSource"; break;
    case NIC_FMT_MP1: case NIC_FMT_MP2: case NIC_FMT_MP3: s += "use NicMPG123Source or NicSource"; break;
    case NIC_FMT_DTS: s += me == "dts" ? "this is a valid DTS stream, the error is elsewhere" : "use NicDTSSource"; break;
    default: s += me == "dts" ? "this is a valid DTS-HD stream, the error is elsewhere" : "use NicDTSSource (it decodes the DTS core only)"; break;
    }
    return s + ")";
}

std::string NicDetectHint(const char* path, const char* self) {
    NicFormatInfo f;
    if (!path || !NicDetectFile(path, f)) return "";
    return HintFor(f, self);
}

bool NicDetectIncompatible(const char* path, const char* self, std::string& why) {
    NicFormatInfo f;
    if (!path || !NicDetectFile(path, f)) return false;
    const std::string me = self ? self : "";
    bool dts = f.format == NIC_FMT_DTS || f.format == NIC_FMT_DTSHD_HRA || f.format == NIC_FMT_DTSHD_MA || f.format == NIC_FMT_DTSHD_LBR;
    bool mlp = f.format == NIC_FMT_TRUEHD || f.format == NIC_FMT_MLP;
    bool other = f.format == NIC_FMT_MP1 || f.format == NIC_FMT_MP2 || f.format == NIC_FMT_MP3 || f.format == NIC_FMT_WAV;
    bool bad = false;
    if (me == "dts") bad = f.format == NIC_FMT_AC3 || f.format == NIC_FMT_EAC3 || mlp || other;
    else if (me == "mlp") bad = f.format == NIC_FMT_AC3 || f.format == NIC_FMT_EAC3 || dts || other;
    else if (me == "ac3" || me == "eac3") bad = dts || other || (mlp && !f.ac3core);
    if (bad) why = HintFor(f, self);
    return bad;
}
