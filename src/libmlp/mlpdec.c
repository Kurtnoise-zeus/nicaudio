/*-----------------------------------------------------------------------------
    mlpdec.c - MLP / Dolby TrueHD lossless decoder (see mlpdec.h)

    The syntax elements and the decoding steps follow libavcodec/mlpdec.c (Ian Caulfield, Ramiro Polla,
    Jai Menon, FFmpeg contributors; LGPL 2.1 or later), which is the reference this implementation is
    checked against bit for bit.
-----------------------------------------------------------------------------*/
#include "mlpdec.h"

#include <string.h>
#include <stdlib.h>

#define MAX_CHANNELS        8
#define MAX_SUBSTREAMS      4
#define MAX_BLOCKSIZE       MLP_MAX_BLOCKSIZE
#define MAX_BLOCKSIZE_POW2  256
#define MAX_FIR_ORDER       8
#define MAX_IIR_ORDER       4
#define NUM_FILTERS         2
#define FIR 0
#define IIR 1
#define MAX_MATRIX_CHANNEL_MLP      5
#define MAX_MATRIX_CHANNEL_TRUEHD   7
#define MAX_MATRICES_MLP            6
#define MAX_MATRICES_TRUEHD         8
#define MAX_SAMPLERATE      192000
#define PARAM_BLOCKSIZE     (1 << 7)
#define PARAM_MATRIX        (1 << 6)
#define PARAM_OUTSHIFT      (1 << 5)
#define PARAM_QUANTSTEP     (1 << 4)
#define PARAM_FIR           (1 << 3)
#define PARAM_IIR           (1 << 2)
#define PARAM_HUFFOFFSET    (1 << 1)
#define PARAM_PRESENCE      (1 << 0)

#define BIT(c) (1ULL << (c))
#define M_STEREO   (BIT(MLPCH_FL) | BIT(MLPCH_FR))
#define M_SURR     (M_STEREO | BIT(MLPCH_FC))
#define M_QUAD     (M_STEREO | BIT(MLPCH_BL) | BIT(MLPCH_BR))
#define M_50BACK   (M_SURR | BIT(MLPCH_BL) | BIT(MLPCH_BR))
#define M_51BACK   (M_50BACK | BIT(MLPCH_LFE))
#define M_50       (M_SURR | BIT(MLPCH_SL) | BIT(MLPCH_SR))
#define M_51       (M_50 | BIT(MLPCH_LFE))

/* ------------------------------------------------------------------------------------------------ tables */
static const uint8_t k_huff[3][18][2] = {
    { {0x01, 9}, {0x01, 8}, {0x01, 7}, {0x01, 6}, {0x01, 5}, {0x01, 4}, {0x01, 3},
      {0x04, 3}, {0x05, 3}, {0x06, 3}, {0x07, 3},
      {0x03, 3}, {0x05, 4}, {0x09, 5}, {0x11, 6}, {0x21, 7}, {0x41, 8}, {0x81, 9} },
    { {0x01, 9}, {0x01, 8}, {0x01, 7}, {0x01, 6}, {0x01, 5}, {0x01, 4}, {0x01, 3},
      {0x02, 2}, {0x03, 2},
      {0x03, 3}, {0x05, 4}, {0x09, 5}, {0x11, 6}, {0x21, 7}, {0x41, 8}, {0x81, 9} },
    { {0x01, 9}, {0x01, 8}, {0x01, 7}, {0x01, 6}, {0x01, 5}, {0x01, 4}, {0x01, 3},
      {0x01, 1},
      {0x03, 3}, {0x05, 4}, {0x09, 5}, {0x11, 6}, {0x21, 7}, {0x41, 8}, {0x81, 9} }
};
static const int k_huff_n[3] = { 18, 16, 15 };

static const int8_t k_noise[256] = {
     30,  51,  22,  54,   3,   7,  -4,  38,  14,  55,  46,  81,  22,  58,  -3,   2,
     52,  31,  -7,  51,  15,  44,  74,  30,  85, -17,  10,  33,  18,  80,  28,  62,
     10,  32,  23,  69,  72,  26,  35,  17,  73,  60,   8,  56,   2,   6,  -2,  -5,
     51,   4,  11,  50,  66,  76,  21,  44,  33,  47,   1,  26,  64,  48,  57,  40,
     38,  16, -10, -28,  92,  22, -18,  29, -10,   5, -13,  49,  19,  24,  70,  34,
     61,  48,  30,  14,  -6,  25,  58,  33,  42,  60,  67,  17,  54,  17,  22,  30,
     67,  44,  -9,  50, -11,  43,  40,  32,  59,  82,  13,  49, -14,  55,  60,  36,
     48,  49,  31,  47,  15,  12,   4,  65,   1,  23,  29,  39,  45,  -2,  84,  69,
      0,  72,  37,  57,  27,  41, -15, -16,  35,  31,  14,  61,  24,   0,  27,  24,
     16,  41,  55,  34,  53,   9,  56,  12,  25,  29,  53,   5,  20, -20,  -8,  20,
     13,  28,  -3,  78,  38,  16,  11,  62,  46,  29,  21,  24,  46,  65,  43, -23,
     89,  18,  74,  21,  38, -12,  19,  12, -19,   8,  15,  33,   4,  57,   9,  -8,
     36,  35,  26,  28,   7,  83,  63,  79,  75,  11,   3,  87,  37,  47,  34,  40,
     39,  19,  20,  42,  27,  34,  39,  77,  13,  42,  59,  64,  45,  -1,  32,  37,
     45,  -5,  53,  -6,   7,  36,  50,  23,   6,  32,   9, -21,  18,  71,  27,  52,
    -25,  31,  35,  42,  -1,  68,  63,  52,  26,  43,  66,  37,  41,  25,  40,  70,
};

static const uint8_t k_mlp_channels[32] = { 1, 2, 3, 4, 3, 4, 5, 3, 4, 5, 4, 5, 6, 4, 5, 4, 5, 6, 5, 5, 6 };
static const uint8_t k_thd_chancount[13] = { 2, 1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 1, 1 };

static uint64_t mlp_layout(int arr)
{
    switch (arr) {
    case 0: return BIT(MLPCH_FC);
    case 1: return M_STEREO;
    case 2: return M_STEREO | BIT(MLPCH_BC);
    case 3: return M_QUAD;
    case 4: return M_STEREO | BIT(MLPCH_LFE);
    case 5: return M_STEREO | BIT(MLPCH_BC) | BIT(MLPCH_LFE);
    case 6: return M_QUAD | BIT(MLPCH_LFE);
    case 7: return M_SURR;
    case 8: return M_SURR | BIT(MLPCH_BC);
    case 9: return M_50BACK;
    case 10: return M_SURR | BIT(MLPCH_LFE);
    case 11: return M_SURR | BIT(MLPCH_BC) | BIT(MLPCH_LFE);
    case 12: return M_51BACK;
    case 13: return M_SURR | BIT(MLPCH_BC);
    case 14: return M_50BACK;
    case 15: return M_SURR | BIT(MLPCH_LFE);
    case 16: return M_SURR | BIT(MLPCH_BC) | BIT(MLPCH_LFE);
    case 17: return M_51BACK;
    case 18: return M_QUAD | BIT(MLPCH_LFE);
    case 19: return M_50BACK;
    case 20: return M_51BACK;
    }
    return 0;
}

static uint64_t thd_layout_bit(int i)
{
    switch (i) {
    case 0: return M_STEREO;
    case 1: return BIT(MLPCH_FC);
    case 2: return BIT(MLPCH_LFE);
    case 3: return BIT(MLPCH_SL) | BIT(MLPCH_SR);
    case 4: return BIT(MLPCH_TFL) | BIT(MLPCH_TFR);
    case 5: return BIT(MLPCH_FLC) | BIT(MLPCH_FRC);
    case 6: return BIT(MLPCH_BL) | BIT(MLPCH_BR);
    case 7: return BIT(MLPCH_BC);
    case 8: return BIT(MLPCH_TC);
    case 9: return BIT(MLPCH_SDL) | BIT(MLPCH_SDR);
    case 10: return BIT(MLPCH_WL) | BIT(MLPCH_WR);
    case 11: return BIT(MLPCH_TFC);
    case 12: return BIT(MLPCH_LFE2);
    }
    return 0;
}

static uint64_t thd_layout(unsigned map) { uint64_t m = 0; int i; for (i = 0; i < 13; i++) if (map >> i & 1) m |= thd_layout_bit(i); return m; }

static const uint8_t k_thd_order[20] = { MLPCH_FL, MLPCH_FR, MLPCH_FC, MLPCH_LFE, MLPCH_SL, MLPCH_SR, MLPCH_TFL, MLPCH_TFR,
    MLPCH_FLC, MLPCH_FRC, MLPCH_BL, MLPCH_BR, MLPCH_BC, MLPCH_TC, MLPCH_SDL, MLPCH_SDR, MLPCH_WL, MLPCH_WR, MLPCH_TFC, MLPCH_LFE2 };

static int popcount64(uint64_t v) { int n = 0; while (v) { n += (int)(v & 1); v >>= 1; } return n; }

/* ------------------------------------------------------------------------------------------------ bit reader */
typedef struct { const uint8_t *b; uint32_t pos, size; } br_t;      /* sizes in bits; the buffer has >= 8 bytes of padding */

static inline uint32_t br_get(br_t *g, int n)
{
    uint64_t w; uint32_t v; const uint8_t *p;
    if (n <= 0) return 0;
    p = g->b + (g->pos >> 3);
    w = ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
        ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) | ((uint64_t)p[6] << 8) | p[7];
    v = (uint32_t)((w << (g->pos & 7)) >> (64 - n));
    g->pos += (uint32_t)n;
    return v;
}
static inline uint32_t br_peek(const br_t *g, int n) { br_t t = *g; return br_get(&t, n); }
static inline int32_t br_sget(br_t *g, int n) { int32_t v = (int32_t)br_get(g, n); return n ? (v << (32 - n)) >> (32 - n) : 0; }
static inline void br_skip(br_t *g, int n) { g->pos += (uint32_t)n; }

/* ------------------------------------------------------------------------------------------------ decoder state */
typedef struct { uint8_t order, shift; int32_t state[MAX_FIR_ORDER]; } filter_t;
typedef struct {
    filter_t filt[NUM_FILTERS];
    int32_t  coeff[NUM_FILTERS][MAX_FIR_ORDER];
    int16_t  huff_offset;
    int32_t  sign_huff_offset;
    uint8_t  codebook, huff_lsbs;
} chparams_t;

typedef struct {
    uint8_t  restart_seen, end_of_stream;
    uint16_t noise_type;
    uint8_t  min_channel, max_channel;
    uint64_t coded_channels;
    uint8_t  max_matrix_channel;
    uint8_t  ch_assign[MAX_CHANNELS];
    uint64_t mask;
    chparams_t cp[MAX_CHANNELS];
    uint8_t  noise_shift;
    uint32_t noisegen_seed;
    uint8_t  data_check_present;
    uint8_t  param_presence_flags;
    uint8_t  num_primitive_matrices;
    uint8_t  matrix_out_ch[MAX_MATRICES_TRUEHD];
    uint8_t  lsb_bypass[MAX_MATRICES_TRUEHD];
    int32_t  matrix_coeff[MAX_MATRICES_TRUEHD][MAX_CHANNELS + 2];
    uint8_t  matrix_noise_shift[MAX_MATRICES_TRUEHD];
    uint8_t  quant_step_size[MAX_CHANNELS];
    uint16_t blocksize, blockpos;
    int8_t   output_shift[MAX_CHANNELS];
} substream_t;

struct mlp_dec_s {
    int         truehd;
    int         params_valid;
    int         num_substreams, substream_info, max_decoded_substream;
    int         needs_reordering;
    int         access_unit_size, access_unit_size_pow2;
    int         nb_channels;                       /* channels of the decoded presentation */
    int         downmix;                           /* 0, 2, 6 */
    uint64_t    downmix_mask;
    int         matrix_changed;
    int         filter_changed[MAX_CHANNELS][NUM_FILTERS];
    substream_t sub[MAX_SUBSTREAMS];
    int8_t      noise_buffer[MAX_BLOCKSIZE_POW2];
    int8_t      bypassed_lsbs[MAX_BLOCKSIZE][MAX_CHANNELS];
    int32_t     sample_buffer[MAX_BLOCKSIZE][MAX_CHANNELS];
    uint8_t     *work; size_t work_cap;
    mlp_info_t  info;
    int         arrangement;
};

/* huffman lookup: 9 bit prefix -> (symbol << 4) | length, 0 = invalid */
static uint16_t g_lut[3][512];
static int g_lut_ready;

static void init_static(void)
{
    int t, s, i;
    if (g_lut_ready) return;
    memset(g_lut, 0, sizeof g_lut);
    for (t = 0; t < 3; t++)
        for (s = 0; s < k_huff_n[t]; s++) {
            int len = k_huff[t][s][1], code = k_huff[t][s][0];
            int base = code << (9 - len), cnt = 1 << (9 - len);
            for (i = 0; i < cnt; i++) g_lut[t][base + i] = (uint16_t)((s << 4) | len);
        }
    g_lut_ready = 1;
}

mlp_dec_t *mlp_create(void)
{
    mlp_dec_t *m = (mlp_dec_t *)calloc(1, sizeof *m);
    if (m) init_static();
    return m;
}
void mlp_destroy(mlp_dec_t *m) { if (m) { free(m->work); free(m); } }
const mlp_info_t *mlp_get_info(const mlp_dec_t *m) { return &m->info; }

void mlp_set_presentation(mlp_dec_t *m, int downmix)
{
    m->downmix = downmix;
    m->downmix_mask = downmix == 2 ? M_STEREO : downmix == 6 ? M_51 : 0;
}

void mlp_flush(mlp_dec_t *m)
{
    int s;
    m->params_valid = 0;
    for (s = 0; s < MAX_SUBSTREAMS; s++) { m->sub[s].restart_seen = 0; m->sub[s].end_of_stream = 0; }
}

/* ------------------------------------------------------------------------------------------------ major sync */
static int samplerate_of(int in) { return in == 0xF ? 0 : (in & 8 ? 44100 : 48000) << (in & 7); }
static int thd_channels(unsigned map) { int n = 0, i; for (i = 0; i < 13; i++) if (map >> i & 1) n += k_thd_chancount[i]; return n; }

typedef struct {
    int type, header_size, bits, sr, ratebits, access_unit_size, access_unit_size_pow2, num_substreams, substream_info, ext_info;
    int arrangement, ch1, ch2;
    uint64_t layout1, layout2, layout_mlp;
    int mod0, mod1, mod2;
} major_t;

static int read_major(const uint8_t *buf, int size, major_t *mh)
{
    br_t g; uint8_t pad[64]; int hs = 28, quants[3] = { 16, 20, 24 }, g2sr;
    if (size < 28) return -1;
    if (!(buf[0] == 0xF8 && buf[1] == 0x72 && buf[2] == 0x6F && (buf[3] == 0xBA || buf[3] == 0xBB))) return -1;
    if (buf[3] == 0xBA && (buf[25] & 1)) { hs += 2 + (buf[26] >> 4) * 2; }
    if (size < hs || hs > 56) return -1;
    memset(pad, 0, sizeof pad); memcpy(pad, buf, (size_t)hs);
    g.b = pad; g.pos = 0; g.size = (uint32_t)hs * 8;
    br_skip(&g, 24); mh->type = (int)br_get(&g, 8); mh->header_size = hs;
    memset(&mh->layout1, 0, sizeof(uint64_t) * 3);
    mh->mod0 = mh->mod1 = mh->mod2 = 0; mh->ch1 = mh->ch2 = 0;
    if (mh->type == 0xBB) {
        int q1 = (int)br_get(&g, 4), q2 = (int)br_get(&g, 4);
        mh->bits = q1 < 3 ? quants[q1] : 0; (void)q2;
        mh->ratebits = (int)br_get(&g, 4); mh->sr = samplerate_of(mh->ratebits);
        g2sr = samplerate_of((int)br_get(&g, 4));
        if (g2sr && g2sr != mh->sr) return -1;
        br_skip(&g, 11);
        mh->arrangement = (int)br_get(&g, 5);
        mh->ch1 = mh->arrangement < 21 ? k_mlp_channels[mh->arrangement] : 0;
        mh->layout_mlp = mlp_layout(mh->arrangement);
        if (!mh->ch1) return -1;
    } else {
        mh->bits = 24;
        mh->ratebits = (int)br_get(&g, 4); mh->sr = samplerate_of(mh->ratebits);
        br_skip(&g, 4);
        mh->mod0 = (int)br_get(&g, 2); mh->mod1 = (int)br_get(&g, 2);
        mh->arrangement = (int)br_get(&g, 5);
        mh->ch1 = thd_channels((unsigned)mh->arrangement); mh->layout1 = thd_layout((unsigned)mh->arrangement);
        mh->mod2 = (int)br_get(&g, 2);
        { unsigned a2 = br_get(&g, 13); mh->ch2 = thd_channels(a2); mh->layout2 = thd_layout(a2); }
    }
    if (!mh->bits || !mh->sr || mh->sr > MAX_SAMPLERATE) return -1;
    mh->access_unit_size = 40 << (mh->ratebits & 7);
    mh->access_unit_size_pow2 = 64 << (mh->ratebits & 7);
    if (mh->access_unit_size > MAX_BLOCKSIZE || mh->access_unit_size_pow2 > MAX_BLOCKSIZE_POW2) return -1;
    br_skip(&g, 48); br_skip(&g, 1); br_skip(&g, 15);
    mh->num_substreams = (int)br_get(&g, 4);
    br_skip(&g, 2);
    mh->ext_info = (int)br_get(&g, 2);
    mh->substream_info = (int)br_get(&g, 8);
    if (mh->num_substreams == 0 || mh->num_substreams > MAX_SUBSTREAMS) return -1;
    if (mh->type == 0xBB && mh->num_substreams > 2) return -1;
    return 0;
}

int mlp_parse_major_sync(const uint8_t *buf, int size, mlp_info_t *info)
{
    major_t mh;
    if (read_major(buf, size, &mh) < 0) return -1;
    memset(info, 0, sizeof *info);
    info->is_truehd = mh.type == 0xBA; info->sample_rate = mh.sr; info->bits = mh.bits;
    info->access_unit_size = mh.access_unit_size; info->num_substreams = mh.num_substreams; info->substream_info = mh.substream_info;
    info->atmos = mh.type == 0xBA && mh.num_substreams == 4 && (mh.substream_info >> 7) == 1;
    return 0;
}

static int apply_major(mlp_dec_t *m, const major_t *mh)
{
    int s;
    m->truehd = mh->type == 0xBA;
    m->access_unit_size = mh->access_unit_size; m->access_unit_size_pow2 = mh->access_unit_size_pow2;
    m->num_substreams = mh->num_substreams; m->substream_info = mh->substream_info;
    m->max_decoded_substream = m->num_substreams - 1 < 2 ? m->num_substreams - 1 : 2;
    m->info.is_truehd = m->truehd; m->info.sample_rate = mh->sr; m->info.bits = mh->bits;
    m->info.access_unit_size = mh->access_unit_size; m->info.num_substreams = mh->num_substreams;
    m->info.substream_info = mh->substream_info;
    m->info.atmos = m->truehd && m->num_substreams == 4 && (m->substream_info >> 7) == 1;
    m->params_valid = 1;
    for (s = 0; s < MAX_SUBSTREAMS; s++) m->sub[s].restart_seen = 0;
    m->arrangement = mh->arrangement;
    if (!m->truehd) {
        int sub = mh->num_substreams > 1;
        if (sub) m->sub[0].mask = M_STEREO;
        m->sub[sub].mask = mh->layout_mlp;
    } else {
        int sub;
        m->sub[1].mask = mh->layout1;
        if (mh->ch1 == 2 && mh->ch2 == 2) m->sub[0].mask = M_STEREO;
        if ((sub = (mh->num_substreams > 1))) m->sub[0].mask = M_STEREO;
        if (mh->num_substreams == 1 && mh->ch1 == 1 && mh->ch2 == 1) m->sub[0].mask = BIT(MLPCH_FC);
        if (mh->num_substreams > 2) m->sub[2].mask = mh->layout2 ? mh->layout2 : mh->layout1;
        if (mh->num_substreams == 2 && (m->downmix == 0 || m->downmix > 2)) m->sub[1].mask = mh->layout2;
        /* a single substream presentation: nothing above names its layout, take the richest one the header gives */
        if (mh->num_substreams == 1 && !m->sub[0].mask) m->sub[0].mask = mh->layout2 ? mh->layout2 : mh->layout1;
    }
    m->needs_reordering = mh->arrangement >= 18 && mh->arrangement <= 20;
    return 0;
}

/* ------------------------------------------------------------------------------------------------ parameters */
static int32_t sign_huff(const substream_t *s, unsigned ch)
{
    const chparams_t *cp = &s->cp[ch];
    int lsb_bits = cp->huff_lsbs - s->quant_step_size[ch];
    int sign_shift = lsb_bits + (cp->codebook ? 2 - cp->codebook : -1);
    int32_t off = cp->huff_offset;
    if (cp->codebook > 0) off -= 7 << lsb_bits;
    if (sign_shift >= 0) off -= 1 << sign_shift;
    return off;
}

static int thd_extract(uint64_t mask, int index)
{
    int i;
    if (popcount64(mask) <= index) return -1;
    for (i = 0; i < 20; i++)
        if ((mask >> k_thd_order[i] & 1) && !index--) return k_thd_order[i];
    return -1;
}

static int read_restart(mlp_dec_t *m, br_t *g, unsigned substr)
{
    substream_t *s = &m->sub[substr];
    unsigned ch;
    int min_channel, max_channel, max_mat, noise_type;
    const int std_max = m->truehd ? MAX_MATRIX_CHANNEL_TRUEHD : MAX_MATRIX_CHANNEL_MLP;

    if (br_get(g, 13) != (0x31eau >> 1)) return -1;
    noise_type = (int)br_get(g, 1);
    if (!m->truehd && noise_type) return -1;
    br_skip(g, 16);
    min_channel = (int)br_get(g, 4); max_channel = (int)br_get(g, 4); max_mat = (int)br_get(g, 4);
    if (max_mat > std_max) return -1;
    if (max_mat > MAX_MATRIX_CHANNEL_MLP && !noise_type) return -1;
    if (max_channel + 1 > MAX_CHANNELS || max_channel + 1 < min_channel) return -1;

    s->min_channel = (uint8_t)min_channel; s->max_channel = (uint8_t)max_channel;
    s->coded_channels = ((1ULL << (max_channel - min_channel + 1)) - 1) << min_channel;
    s->max_matrix_channel = (uint8_t)max_mat; s->noise_type = (uint16_t)noise_type;

    if (m->downmix_mask && (s->mask & m->downmix_mask) == m->downmix_mask && m->max_decoded_substream > (int)substr)
        m->max_decoded_substream = (int)substr;

    s->noise_shift = (uint8_t)br_get(g, 4);
    s->noisegen_seed = br_get(g, 23);
    br_skip(g, 19);
    s->data_check_present = (uint8_t)br_get(g, 1);
    br_skip(g, 8);                                    /* lossless check byte */
    br_skip(g, 16);

    memset(s->ch_assign, 0, sizeof s->ch_assign);
    for (ch = 0; ch <= s->max_matrix_channel; ch++) {
        int a = (int)br_get(g, 6);
        if (m->truehd) {
            int c = thd_extract(s->mask, a), idx = -1, i;
            if (c >= 0) { idx = 0; for (i = 0; i < c; i++) if (s->mask >> i & 1) idx++; }
            a = idx;
        }
        if (a < 0 || a > s->max_matrix_channel) return -1;
        s->ch_assign[a] = (uint8_t)ch;
    }
    br_skip(g, 8);                                    /* restart header checksum */

    s->param_presence_flags = 0xff; s->num_primitive_matrices = 0; s->blocksize = 8;
    memset(s->output_shift, 0, sizeof s->output_shift);
    memset(s->quant_step_size, 0, sizeof s->quant_step_size);
    for (ch = s->min_channel; ch <= s->max_channel; ch++) {
        chparams_t *cp = &s->cp[ch];
        int f;
        for (f = 0; f < NUM_FILTERS; f++) { cp->filt[f].order = 0; cp->filt[f].shift = 0; memset(cp->filt[f].state, 0, sizeof cp->filt[f].state); }
        cp->huff_offset = 0; cp->sign_huff_offset = -(1 << 23); cp->codebook = 0; cp->huff_lsbs = 24;
    }

    if ((int)substr == m->max_decoded_substream) {
        m->nb_channels = popcount64(s->mask);
        m->info.mask = s->mask; m->info.channels = m->nb_channels;
        if (!m->truehd && m->needs_reordering) {
            if (s->mask == (M_QUAD | BIT(MLPCH_LFE)) || s->mask == M_50BACK) {
                int i = s->ch_assign[4];
                s->ch_assign[4] = s->ch_assign[3]; s->ch_assign[3] = s->ch_assign[2]; s->ch_assign[2] = (uint8_t)i;
            } else if (s->mask == M_51BACK) {
                uint8_t t = s->ch_assign[2]; s->ch_assign[2] = s->ch_assign[4]; s->ch_assign[4] = t;
                t = s->ch_assign[3]; s->ch_assign[3] = s->ch_assign[5]; s->ch_assign[5] = t;
            }
        }
    }
    return 0;
}

static int read_filter(mlp_dec_t *m, br_t *g, unsigned substr, unsigned channel, unsigned filter)
{
    substream_t *s = &m->sub[substr];
    filter_t *fp = &s->cp[channel].filt[filter];
    const int max_order = filter ? MAX_IIR_ORDER : MAX_FIR_ORDER;
    int i, order;

    if (m->filter_changed[channel][filter]++ > 1) return -1;
    order = (int)br_get(g, 4);
    if (order > max_order) return -1;
    fp->order = (uint8_t)order;
    if (order > 0) {
        int32_t *fc = s->cp[channel].coeff[filter];
        int coeff_bits, coeff_shift;
        fp->shift = (uint8_t)br_get(g, 4);
        coeff_bits = (int)br_get(g, 5); coeff_shift = (int)br_get(g, 3);
        if (coeff_bits < 1 || coeff_bits > 16) return -1;
        if (coeff_bits + coeff_shift > 16) return -1;
        for (i = 0; i < order; i++) fc[i] = br_sget(g, coeff_bits) * (1 << coeff_shift);
        if (br_get(g, 1)) {
            int state_bits, state_shift;
            if (filter == FIR) return -1;
            state_bits = (int)br_get(g, 4); state_shift = (int)br_get(g, 4);
            for (i = 0; i < order; i++) fp->state[i] = state_bits ? br_sget(g, state_bits) * (1 << state_shift) : 0;
        }
    }
    return 0;
}

static int read_matrix(mlp_dec_t *m, unsigned substr, br_t *g)
{
    substream_t *s = &m->sub[substr];
    unsigned mat, ch;
    const int max_mats = m->truehd ? MAX_MATRICES_TRUEHD : MAX_MATRICES_MLP;

    if (m->matrix_changed++ > 1) return -1;
    s->num_primitive_matrices = (uint8_t)br_get(g, 4);
    if (s->num_primitive_matrices > max_mats) goto error;
    for (mat = 0; mat < s->num_primitive_matrices; mat++) {
        int frac_bits, max_chan;
        s->matrix_out_ch[mat] = (uint8_t)br_get(g, 4);
        frac_bits = (int)br_get(g, 4);
        s->lsb_bypass[mat] = (uint8_t)br_get(g, 1);
        if (s->matrix_out_ch[mat] > s->max_matrix_channel) goto error;
        if (frac_bits > 14) goto error;
        max_chan = s->max_matrix_channel;
        if (!s->noise_type) max_chan += 2;
        for (ch = 0; (int)ch <= max_chan; ch++) {
            int coeff_val = 0;
            if (br_get(g, 1)) coeff_val = br_sget(g, frac_bits + 2);
            s->matrix_coeff[mat][ch] = coeff_val * (1 << (14 - frac_bits));
        }
        s->matrix_noise_shift[mat] = s->noise_type ? (uint8_t)br_get(g, 4) : 0;
    }
    return 0;
error:
    s->num_primitive_matrices = 0;
    memset(s->matrix_out_ch, 0, sizeof s->matrix_out_ch);
    return -1;
}

static int read_channel_params(mlp_dec_t *m, unsigned substr, br_t *g, unsigned ch)
{
    substream_t *s = &m->sub[substr];
    chparams_t *cp = &s->cp[ch];
    filter_t *fir = &cp->filt[FIR], *iir = &cp->filt[IIR];

    if ((s->param_presence_flags & PARAM_FIR) && br_get(g, 1)) if (read_filter(m, g, substr, ch, FIR) < 0) return -1;
    if ((s->param_presence_flags & PARAM_IIR) && br_get(g, 1)) if (read_filter(m, g, substr, ch, IIR) < 0) return -1;
    if (fir->order + iir->order > 8) return -1;
    if (fir->order && iir->order && fir->shift != iir->shift) return -1;
    if (!fir->order && iir->order) fir->shift = iir->shift;
    if ((s->param_presence_flags & PARAM_HUFFOFFSET) && br_get(g, 1)) cp->huff_offset = (int16_t)br_sget(g, 15);
    cp->codebook = (uint8_t)br_get(g, 2);
    cp->huff_lsbs = (uint8_t)br_get(g, 5);
    if (cp->codebook > 0 && cp->huff_lsbs > 24) { cp->huff_lsbs = 0; return -1; }
    return 0;
}

static int read_decoding_params(mlp_dec_t *m, br_t *g, unsigned substr)
{
    substream_t *s = &m->sub[substr];
    unsigned ch; int ret = 0; unsigned recompute = 0;

    if ((s->param_presence_flags & PARAM_PRESENCE) && br_get(g, 1)) s->param_presence_flags = (uint8_t)br_get(g, 8);
    if ((s->param_presence_flags & PARAM_BLOCKSIZE) && br_get(g, 1)) {
        s->blocksize = (uint16_t)br_get(g, 9);
        if (s->blocksize < 8 || s->blocksize > m->access_unit_size) { s->blocksize = 0; return -1; }
    }
    if ((s->param_presence_flags & PARAM_MATRIX) && br_get(g, 1)) if (read_matrix(m, substr, g) < 0) return -1;
    if ((s->param_presence_flags & PARAM_OUTSHIFT) && br_get(g, 1)) {
        for (ch = 0; ch <= s->max_matrix_channel; ch++) {
            s->output_shift[ch] = (int8_t)br_sget(g, 4);
            if (s->output_shift[ch] < 0) s->output_shift[ch] = 0;
        }
    }
    if ((s->param_presence_flags & PARAM_QUANTSTEP) && br_get(g, 1))
        for (ch = 0; ch <= s->max_channel; ch++) { s->quant_step_size[ch] = (uint8_t)br_get(g, 4); recompute |= 1u << ch; }

    for (ch = s->min_channel; ch <= s->max_channel; ch++)
        if (br_get(g, 1)) {
            recompute |= 1u << ch;
            if ((ret = read_channel_params(m, substr, g, ch)) < 0) goto fail;
        }
fail:
    for (ch = 0; ch <= s->max_channel; ch++)
        if (recompute & (1u << ch)) {
            chparams_t *cp = &s->cp[ch];
            if (cp->codebook > 0 && cp->huff_lsbs < s->quant_step_size[ch]) { ret = -1; s->quant_step_size[ch] = 0; }
            cp->sign_huff_offset = sign_huff(s, ch);
        }
    return ret;
}

/* ------------------------------------------------------------------------------------------------ audio data */
static int read_huff_channels(mlp_dec_t *m, br_t *g, unsigned substr, unsigned pos)
{
    substream_t *s = &m->sub[substr];
    unsigned mat, channel;
    for (mat = 0; mat < s->num_primitive_matrices; mat++)
        if (s->lsb_bypass[mat]) m->bypassed_lsbs[pos + s->blockpos][mat] = (int8_t)br_get(g, 1);
    for (channel = s->min_channel; channel <= s->max_channel; channel++) {
        chparams_t *cp = &s->cp[channel];
        int codebook = cp->codebook, qss = s->quant_step_size[channel], lsb_bits = cp->huff_lsbs - qss, result = 0;
        if (codebook > 0) {
            uint16_t e = g_lut[codebook - 1][br_peek(g, 9)];
            if (!e) return -1;
            br_skip(g, e & 15); result = e >> 4;
        }
        if (lsb_bits > 0) result = (int)(((unsigned)result << lsb_bits) + br_get(g, lsb_bits));
        result += cp->sign_huff_offset;
        result *= 1 << qss;
        m->sample_buffer[pos + s->blockpos][channel] = result;
    }
    return 0;
}

static void filter_channel(mlp_dec_t *m, unsigned substr, unsigned channel)
{
    substream_t *s = &m->sub[substr];
    const int32_t *fircoeff = s->cp[channel].coeff[FIR], *iircoeff = s->cp[channel].coeff[IIR];
    int32_t fbuf[MAX_BLOCKSIZE + MAX_FIR_ORDER], ibuf[MAX_BLOCKSIZE + MAX_FIR_ORDER];
    int32_t *firbuf = fbuf + MAX_BLOCKSIZE, *iirbuf = ibuf + MAX_BLOCKSIZE;
    filter_t *fir = &s->cp[channel].filt[FIR], *iir = &s->cp[channel].filt[IIR];
    unsigned filter_shift = fir->shift;
    int32_t mask = -(1 << s->quant_step_size[channel]);
    int firorder = fir->order, iirorder = iir->order, i, order;
    int32_t *sb = &m->sample_buffer[s->blockpos][channel];

    memcpy(firbuf, fir->state, MAX_FIR_ORDER * sizeof(int32_t));
    memcpy(iirbuf, iir->state, MAX_IIR_ORDER * sizeof(int32_t));
    {
        int32_t *fb = firbuf, *ib = iirbuf;
        for (i = 0; i < s->blocksize; i++) {
            int32_t residual = *sb, result;
            int64_t accum = 0;
            for (order = 0; order < firorder; order++) accum += (int64_t)fb[order] * fircoeff[order];
            for (order = 0; order < iirorder; order++) accum += (int64_t)ib[order] * iircoeff[order];
            accum >>= filter_shift;
            result = (int32_t)(((int64_t)accum + residual) & mask);
            *--fb = result;
            *--ib = (int32_t)(result - accum);
            *sb = result;
            sb += MAX_CHANNELS;
        }
    }
    memcpy(fir->state, firbuf - s->blocksize, MAX_FIR_ORDER * sizeof(int32_t));
    memcpy(iir->state, iirbuf - s->blocksize, MAX_IIR_ORDER * sizeof(int32_t));
}

static int read_block_data(mlp_dec_t *m, br_t *g, unsigned substr)
{
    substream_t *s = &m->sub[substr];
    unsigned i, ch;
    if (s->data_check_present) br_skip(g, 16);
    if (s->blockpos + s->blocksize > m->access_unit_size) return -1;
    memset(&m->bypassed_lsbs[s->blockpos][0], 0, (size_t)s->blocksize * sizeof m->bypassed_lsbs[0]);
    for (i = 0; i < s->blocksize; i++)
        if (read_huff_channels(m, g, substr, i) < 0) return -1;
    for (ch = s->min_channel; ch <= s->max_channel; ch++) filter_channel(m, substr, ch);
    s->blockpos = (uint16_t)(s->blockpos + s->blocksize);
    if (s->data_check_present) br_skip(g, 8);
    return 0;
}

static void gen_2_noise(mlp_dec_t *m, unsigned substr)
{
    substream_t *s = &m->sub[substr];
    unsigned i; uint32_t seed = s->noisegen_seed; unsigned maxchan = s->max_matrix_channel;
    for (i = 0; i < s->blockpos; i++) {
        uint16_t shr7 = (uint16_t)(seed >> 7);
        m->sample_buffer[i][maxchan + 1] = ((int8_t)(seed >> 15)) * (1 << s->noise_shift);
        m->sample_buffer[i][maxchan + 2] = ((int8_t)shr7) * (1 << s->noise_shift);
        seed = (seed << 16) ^ shr7 ^ ((uint32_t)shr7 << 5);
    }
    s->noisegen_seed = seed;
}

static void fill_noise(mlp_dec_t *m, unsigned substr)
{
    substream_t *s = &m->sub[substr];
    int i; uint32_t seed = s->noisegen_seed;
    for (i = 0; i < m->access_unit_size_pow2; i++) {
        uint8_t shr15 = (uint8_t)(seed >> 15);
        m->noise_buffer[i] = k_noise[shr15];
        seed = (seed << 8) ^ shr15 ^ ((uint32_t)shr15 << 5);
    }
    s->noisegen_seed = seed;
}

static int output_data(mlp_dec_t *m, unsigned substr, int32_t *out)
{
    substream_t *s = &m->sub[substr];
    unsigned mat, maxchan, i, oc;
    if (m->nb_channels != s->max_matrix_channel + 1) return -1;
    if (!s->blockpos) return -1;
    maxchan = s->max_matrix_channel;
    if (!s->noise_type) { gen_2_noise(m, substr); maxchan += 2; } else fill_noise(m, substr);

    for (mat = 0; mat < s->num_primitive_matrices; mat++) {
        unsigned dest = s->matrix_out_ch[mat];
        int32_t mask = -(1 << s->quant_step_size[dest]);
        int index = (int)(s->num_primitive_matrices - mat), index2 = 2 * index + 1;
        const int32_t *coeffs = s->matrix_coeff[mat];
        int shift = s->matrix_noise_shift[mat];
        for (i = 0; i < s->blockpos; i++) {
            int64_t accum = 0; unsigned src;
            int32_t *samples = m->sample_buffer[i];
            for (src = 0; src <= maxchan; src++) accum += (int64_t)samples[src] * coeffs[src];
            if (shift) {
                index &= m->access_unit_size_pow2 - 1;
                accum += m->noise_buffer[index] * (1 << (shift + 7));
                index += index2;
            }
            samples[dest] = (int32_t)(((accum >> 14) & mask) + m->bypassed_lsbs[i][mat]);
        }
    }
    for (i = 0; i < s->blockpos; i++)
        for (oc = 0; oc <= s->max_matrix_channel; oc++) {
            int mc = s->ch_assign[oc];
            *out++ = (int32_t)((uint32_t)m->sample_buffer[i][mc] * (1u << s->output_shift[mc]));
        }
    return (int)s->blockpos;
}

/* ------------------------------------------------------------------------------------------------ access unit */
int mlp_decode_au(mlp_dec_t *m, const uint8_t *buf0, int size, int32_t *out, int out_cap)
{
    unsigned length, substr, substream_start = 0, header_size = 4, substr_header_size = 0;
    uint8_t parity_present[MAX_SUBSTREAMS]; uint16_t data_len[MAX_SUBSTREAMS];
    int is_major = 0, nsamp;
    br_t gb; const uint8_t *buf; int msub;

    if (size < 4) return -1;
    length = (unsigned)((buf0[0] << 8 | buf0[1]) & 0xfff) * 2;
    if (length < 4 || (int)length > size) return -1;
    if (m->work_cap < length + 16) { free(m->work); m->work_cap = length + 4096; m->work = (uint8_t *)malloc(m->work_cap); if (!m->work) { m->work_cap = 0; return -1; } }
    memcpy(m->work, buf0, length); memset(m->work + length, 0, 16);
    buf = m->work;
    gb.b = buf + 4; gb.pos = 0; gb.size = (length - 4) * 8;

    if (br_peek(&gb, 31) == (0xf8726fbau >> 1)) {
        major_t mh;
        if (read_major(buf + 4, (int)length - 4, &mh) < 0) { m->params_valid = 0; return -1; }
        apply_major(m, &mh);
        is_major = 1; header_size += (unsigned)mh.header_size;
        br_skip(&gb, mh.header_size * 8);
    }
    if (!m->params_valid) return 0;

    for (substr = 0; substr < (unsigned)m->num_substreams; substr++) {
        int extraword, nonrestart, checkdata; unsigned end;
        extraword = (int)br_get(&gb, 1); nonrestart = (int)br_get(&gb, 1); checkdata = (int)br_get(&gb, 1); br_skip(&gb, 1);
        end = br_get(&gb, 12) * 2;
        substr_header_size += 2;
        if (extraword) { if (!m->truehd) goto error; br_skip(&gb, 16); substr_header_size += 2; }
        if (length < header_size + substr_header_size) goto error;
        if (!(nonrestart ^ is_major)) goto error;
        if (end + header_size + substr_header_size > length) end = length - header_size - substr_header_size;
        if (end < substream_start) goto error;
        if ((int)substr > m->max_decoded_substream) continue;
        parity_present[substr] = (uint8_t)checkdata;
        data_len[substr] = (uint16_t)(end - substream_start);
        substream_start = end;
    }
    buf += header_size + substr_header_size;

    for (substr = 0; (int)substr <= m->max_decoded_substream; substr++) {
        substream_t *s = &m->sub[substr];
        br_t sg; sg.b = buf; sg.pos = 0; sg.size = (uint32_t)data_len[substr] * 8;
        m->matrix_changed = 0; memset(m->filter_changed, 0, sizeof m->filter_changed);
        s->blockpos = 0;
        do {
            if (br_get(&sg, 1)) {
                if (br_get(&sg, 1)) {
                    if (read_restart(m, &sg, substr) < 0) goto next_substr;
                    s->restart_seen = 1;
                }
                if (!s->restart_seen) goto next_substr;
                if (read_decoding_params(m, &sg, substr) < 0) goto next_substr;
            }
            if (!s->restart_seen) goto next_substr;

            if (((m->nb_channels == 6 && ((m->substream_info >> 2) & 0x3) != 0x3) ||
                 (m->nb_channels == 8 && ((m->substream_info >> 4) & 0x7) != 0x7 && ((m->substream_info >> 4) & 0x7) != 0x6 &&
                  ((m->substream_info >> 4) & 0x7) != 0x3)) &&
                substr > 0 && (int)substr < m->max_decoded_substream && (s->min_channel <= m->sub[substr - 1].max_channel))
                goto next_substr;
            if ((int)substr != m->max_decoded_substream && (s->coded_channels & m->sub[m->max_decoded_substream].coded_channels))
                goto next_substr;

            if (read_block_data(m, &sg, substr) < 0) return -1;
            if (sg.pos >= sg.size) goto length_mismatch;
        } while (!br_get(&sg, 1));

        br_skip(&sg, (-(int)sg.pos) & 15);
        if (sg.size - sg.pos >= 32) {
            unsigned shorten;
            if (br_get(&sg, 16) != 0xD234) return -1;
            shorten = br_get(&sg, 16);
            if (m->truehd && (shorten & 0x2000)) { unsigned d = shorten & 0x1FFF; s->blockpos = (uint16_t)(s->blockpos - (d < s->blockpos ? d : s->blockpos)); }
            else if (!m->truehd && shorten != 0xD234) return -1;
            s->end_of_stream = 1;
        }
        if (parity_present[substr]) br_skip(&sg, 16);       /* parity / checksum bytes are not verified */
next_substr:
        buf += data_len[substr];
        continue;
length_mismatch:
        return -1;
    }

    msub = m->max_decoded_substream;
    if (m->sub[msub].blockpos > out_cap) return -1;
    nsamp = output_data(m, (unsigned)msub, out);
    if (nsamp < 0) return -1;
    for (substr = 0; (int)substr <= m->max_decoded_substream; substr++)
        if (m->sub[substr].end_of_stream) { m->sub[substr].end_of_stream = 0; m->params_valid = 0; }
    return nsamp;
error:
    m->params_valid = 0;
    return -1;
}
