/*
 * libeac3 - E-AC-3 decoder for NicAudio. See eac3dec.h for scope and credits.
 */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>

#include "eac3dec.h"
#include "eac3_tables.h"

/* liba52 inverse MDCT (window + overlap-add included) */
extern void a52_imdct_init(uint32_t mm_accel);
extern void a52_imdct_256(float *data, float *delay, float bias);
extern void a52_imdct_512(float *data, float *delay, float bias);

#define CPL_CH 0
#define MAXCH  7            /* coupling + 5 fbw + lfe */
#define SPX_MAX_BANDS 17
#define LEVEL_MINUS_3DB 0.70710678118654752f

enum { EXP_REUSE = 0, EXP_D15, EXP_D25, EXP_D45 };
enum { DBA_REUSE = 0, DBA_NEW, DBA_NONE, DBA_RESERVED };

/* ------------------------------------------------------------------ */
/* bit reader                                                          */
/* ------------------------------------------------------------------ */
typedef struct { const uint8_t *buf; int bits; int pos; int err; } br_t;

static void br_init(br_t *b, const uint8_t *buf, int bytes)
{
    b->buf = buf; b->bits = bytes * 8; b->pos = 0; b->err = 0;
}

static unsigned br_get(br_t *b, int n)
{
    unsigned v = 0;
    int p;
    if (n <= 0) return 0;
    if (b->pos + n > b->bits) { b->err = 1; b->pos = b->bits; return 0; }
    p = b->pos;
    b->pos += n;
    while (n > 0) {
        int off = p & 7, take = 8 - off;
        if (take > n) take = n;
        v = (v << take) | ((b->buf[p >> 3] >> (8 - off - take)) & ((1u << take) - 1));
        p += take; n -= take;
    }
    return v;
}

static int br_get1(br_t *b) { return (int)br_get(b, 1); }

static int br_getsigned(br_t *b, int n)
{
    int v;
    if (n <= 0) return 0;
    v = (int)br_get(b, n);
    if (n < 32 && (v & (1 << (n - 1)))) v -= 1 << n;
    return v;
}

static void br_skip(br_t *b, int n)
{
    if (n < 0) n = 0;
    if (b->pos + n > b->bits) { b->err = 1; b->pos = b->bits; }
    else b->pos += n;
}

/* ------------------------------------------------------------------ */
/* constant data computed once                                         */
/* ------------------------------------------------------------------ */
static int   g_init = 0;
static uint8_t g_ungroup7[128][3];
static int   g_bap1_mant[32][3];
static int   g_bap2_mant[128][3];
static int   g_bap4_mant[128][2];
static int   g_bap3_mant[8];
static int   g_bap5_mant[16];
static float g_scale[25];
static float g_dynrng[256];
static const float g_gain_levels[9] = {
    1.41421356237f, 1.18920711500f, 1.0f, 0.84089641525f, 0.70710678118f,
    0.59460355750f, 0.5f, 0.0f, 0.35355339059f
};

#define SYMDEQ(code, levels) (((code) - ((levels) >> 1)) * (1 << 24) / (levels))

#ifdef EAC3_CONSISTENT_NOISE
static void eac3_crc_init(void);
#endif
static void tables_init(void)
{
    int i;
    if (g_init) return;
    for (i = 0; i < 128; i++) {
        g_ungroup7[i][0] = (uint8_t)(i / 25);
        g_ungroup7[i][1] = (uint8_t)((i % 25) / 5);
        g_ungroup7[i][2] = (uint8_t)((i % 25) % 5);
    }
    for (i = 0; i < 32; i++) {
        g_bap1_mant[i][0] = SYMDEQ(eac3_ac3_ungroup_3_in_5_bits_tab[i][0], 3);
        g_bap1_mant[i][1] = SYMDEQ(eac3_ac3_ungroup_3_in_5_bits_tab[i][1], 3);
        g_bap1_mant[i][2] = SYMDEQ(eac3_ac3_ungroup_3_in_5_bits_tab[i][2], 3);
    }
    for (i = 0; i < 128; i++) {
        g_bap2_mant[i][0] = SYMDEQ(g_ungroup7[i][0], 5);
        g_bap2_mant[i][1] = SYMDEQ(g_ungroup7[i][1], 5);
        g_bap2_mant[i][2] = SYMDEQ(g_ungroup7[i][2], 5);
        g_bap4_mant[i][0] = SYMDEQ(i / 11, 11);
        g_bap4_mant[i][1] = SYMDEQ(i % 11, 11);
    }
    for (i = 0; i < 7; i++)  g_bap3_mant[i] = SYMDEQ(i, 7);
    g_bap3_mant[7] = 0;
    for (i = 0; i < 15; i++) g_bap5_mant[i] = SYMDEQ(i, 15);
    g_bap5_mant[15] = 0;
    for (i = 0; i < 25; i++) g_scale[i] = ldexpf(1.0f, -i);
    for (i = 0; i < 256; i++) {
        int v = (i >> 5) - ((i >> 7) << 3) - 5;
        g_dynrng[i] = ldexpf(1.0f, v) * (float)((i & 0x1F) | 0x20);
    }
#ifdef EAC3_CONSISTENT_NOISE
    eac3_crc_init();
#endif
    a52_imdct_init(0);
    g_init = 1;
}

/* ------------------------------------------------------------------ */
/* decoder state                                                       */
/* ------------------------------------------------------------------ */
struct eac3_dec_s {
    /* options */
    int opt_downmix;
    int opt_coded_order;      /* eac3_decode_frame_ex(): channels in coded order (Ch1..ChN, LFE last) */
    int opt_drc;

    /* frame info */
    eac3_info_t info;
    int fbw_channels, channels, lfe_ch;
    int frame_size;
    int sr_code;
    int center_mix_level, surround_mix_level;

    /* audfrm */
    int snr_offset_strategy;
    int block_switch_syntax, dither_flag_syntax, bit_allocation_syntax;
    int fast_gain_syntax, dba_syntax, skip_syntax;
    int cpl_strategy_exists[6], cpl_in_use[6];
    uint8_t exp_strategy[6][MAXCH];
    int channel_uses_aht[MAXCH];
    int spx_atten_code[MAXCH];
    int first_spx_coords[MAXCH], first_cpl_coords[MAXCH], first_cpl_leak;

    /* syntax state kept across blocks */
    int spx_in_use, channel_uses_spx[MAXCH];
    int spx_dst_start_freq, spx_src_start_freq, spx_dst_end_freq;
    int num_spx_bands;
    uint8_t spx_band_sizes[SPX_MAX_BANDS];
    uint8_t spx_band_struct[17];
    float spx_noise_blend[MAXCH][SPX_MAX_BANDS];
    float spx_signal_blend[MAXCH][SPX_MAX_BANDS];

    int channel_in_cpl[MAXCH];
    int phase_flags_in_use;
    int num_cpl_bands;
    uint8_t cpl_band_sizes[18];
    uint8_t cpl_band_struct[18];
    float cpl_coords[MAXCH][18];
    uint8_t phase_flags[18];

    int num_rematrixing_bands;
    int rematrixing_flags[4];

    int block_switch[MAXCH];
    int dither_flag[MAXCH];
    float dynamic_range[2];

    int start_freq[MAXCH], end_freq[MAXCH], num_exp_groups[MAXCH];
    int8_t dexps[MAXCH][280];
    uint8_t bap[MAXCH][256];
    int16_t psd[MAXCH][256], band_psd[MAXCH][50], mask[MAXCH][50];
    int snr_offset[MAXCH], fast_gain[MAXCH];

    int slow_decay, fast_decay, slow_gain, db_per_bit, floor_;
    int cpl_fast_leak, cpl_slow_leak;
    int dba_mode[MAXCH], dba_nsegs[MAXCH];
    uint8_t dba_offsets[MAXCH][8], dba_lengths[MAXCH][8], dba_values[MAXCH][8];

    /* AHT */
    int32_t pre_mantissa[MAXCH][256][6];

    /* coefficients */
    float coeffs[MAXCH][256];       /* mantissa * 2^-exp * (1/2^23) before gain */
    float tcoeffs[MAXCH][256];      /* scaled for the IMDCT */

    /* time domain */
    float delay[MAXCH][256];
    float pcm[MAXCH][256];

    /* dither */
    uint32_t lfg_state[64];
    uint32_t lfg_index;
};

static unsigned lfg_get(eac3_dec_t *s)
{
    unsigned a = s->lfg_state[s->lfg_index & 63] =
        s->lfg_state[(s->lfg_index - 24) & 63] + s->lfg_state[(s->lfg_index - 55) & 63];
    s->lfg_index++;
    return a;
}

/* Initial state of FFmpeg's av_lfg_init(seed = 0): same noise sequence as FFmpeg's decoder. */
static const uint32_t g_lfg_seed0[64] = {
    0x00000000u,
    0x00000000u,
    0x00000000u,
    0x00000000u,
    0x00000000u,
    0x00000000u,
    0x00000000u,
    0x00000000u,
    0x3b376b5eu,
    0xf56be763u,
    0xcba2a7fcu,
    0x9751b2c7u,
    0x5b1fe69au,
    0x860b05afu,
    0x2b2650cau,
    0x92a97fb0u,
    0x7315e8ebu,
    0x8b6287a3u,
    0x2ddbd8b3u,
    0x1d098ca2u,
    0x6a65b478u,
    0xc9b22db4u,
    0x9637fbcfu,
    0xd4427934u,
    0xb390e2b5u,
    0x92a84d32u,
    0x2110b086u,
    0x25a9182fu,
    0x239295f1u,
    0xc6f846f7u,
    0x5c5b3a51u,
    0xe6a7ba34u,
    0xd6597325u,
    0xa537e3dfu,
    0xcb80e534u,
    0xeaecf2dcu,
    0x9bbb6bd1u,
    0x2ea8bd11u,
    0x8c06ce60u,
    0x6859af1du,
    0xf159f64eu,
    0xc213bd06u,
    0x2a5d7785u,
    0xe621dc54u,
    0xb8cb9a8eu,
    0xe6a491f8u,
    0x85d7df25u,
    0x917d9aeeu,
    0xb156c513u,
    0x5bd929ddu,
    0xf6a9dab1u,
    0xc3ec5f2au,
    0x5215230du,
    0xe2b677d7u,
    0x701e36e7u,
    0x5405e2c7u,
    0xddcb3ae2u,
    0x95b866eau,
    0x1eb13c9au,
    0x346646c2u,
    0x8ba48526u,
    0xb325e9bfu,
    0x29f07d49u,
    0xc986cf38u
};

static void lfg_init(eac3_dec_t *s)
{
    memcpy(s->lfg_state, g_lfg_seed0, sizeof(s->lfg_state));
    s->lfg_index = 0;
}

#ifdef EAC3_CONSISTENT_NOISE
/* CRC table of FFmpeg AV_CRC_32_IEEE (poly 0x04C11DB7, MSB-built table) */
static uint32_t g_crc_tab[256];
static void eac3_crc_init(void)
{
    uint32_t i, j, c;
    for (i = 0; i < 256; i++) {
        c = i << 24;
        for (j = 0; j < 8; j++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : (c << 1);
        g_crc_tab[i] = c;
    }
}

/* Seed the dither generator from the frame bytes (FFmpeg's "consistent noise generation"):
 * the noise of a frame then depends only on the frame itself, so random access gives exactly the
 * same samples as sequential decoding. Off by default: the default matches FFmpeg's sequential
 * noise sequence (seed 0). Define EAC3_CONSISTENT_NOISE to enable. */
static void lfg_seed_from_data(eac3_dec_t *s, const uint8_t *data, unsigned length)
{
    unsigned beg = 0, end, segm, k;
    uint32_t crc = 1;
    s->lfg_index = 0;
    for (segm = 0; segm < 64; segm++) {
        end = (unsigned)(((uint64_t)(segm + 1) * length) / 64);
        for (k = beg; k < end; k++) crc = g_crc_tab[(uint8_t)crc ^ data[k]] ^ (crc >> 8); /* same update as FFmpeg av_crc() */
        s->lfg_state[segm] = crc;
        beg = end;
    }
}
#endif

/* ------------------------------------------------------------------ */
/* syncinfo                                                            */
/* ------------------------------------------------------------------ */
static const int g_sample_rates[3] = { 48000, 44100, 32000 };
static const int g_eac3_blocks[4]  = { 1, 2, 3, 6 };

int eac3_parse_syncinfo(const uint8_t *buf, int avail, eac3_info_t *info)
{
    br_t b;
    eac3_info_t tmp;
    int bsid, fscod;
    if (!info) info = &tmp;
    memset(info, 0, sizeof(*info));
    if (avail < 8 || buf[0] != 0x0B || buf[1] != 0x77) return 0;
    bsid = buf[5] >> 3;                     /* bits 40..44 of the frame: bsid for both syntaxes */
    if (bsid <= 10) {
        info->bsid = bsid;
        return -1;
    }
    if (bsid > 16) return 0;
    br_init(&b, buf, avail);
    br_skip(&b, 16);
    info->strmtyp = (int)br_get(&b, 2);
    info->substreamid = (int)br_get(&b, 3);
    info->frame_size = ((int)br_get(&b, 11) + 1) << 1;
    fscod = (int)br_get(&b, 2);
    if (info->strmtyp == 3 || fscod == 3) return 0;       /* reserved / reduced sample rate */
    info->num_blocks = g_eac3_blocks[br_get(&b, 2)];
    info->sample_rate = g_sample_rates[fscod];
    info->acmod = (int)br_get(&b, 3);
    info->lfeon = br_get1(&b);
    info->bsid = (int)br_get(&b, 5);
    if (info->frame_size < 8) return 0;
    info->channels = eac3_ac3_channels_tab[info->acmod] + info->lfeon;
    if (info->strmtyp == 1) {                               /* dependent: custom channel map */
        int i;
        br_skip(&b, 5);                                     /* dialnorm */
        if (br_get1(&b)) br_skip(&b, 8);                    /* compr */
        if (info->acmod == 0) { br_skip(&b, 5); if (br_get1(&b)) br_skip(&b, 8); }
        if (br_get1(&b)) info->chanmap = (int)br_get(&b, 16);
        (void)i;
        if (b.err) info->chanmap = 0;
    }
    return info->frame_size;
}

int eac3_output_channels(const eac3_info_t *info, int downmix)
{
    int n = info->channels;
    if (downmix > 0 && downmix < n && (downmix == 1 || downmix == 2 || downmix == 4))
        n = downmix;
    return n;
}

/* ------------------------------------------------------------------ */
/* BSI + audio frame header                                            */
/* ------------------------------------------------------------------ */
static int parse_bsi(eac3_dec_t *s, br_t *gb)
{
    int i, acmod = s->info.acmod;
    int addbs;

    br_skip(gb, 16 + 2 + 3 + 11 + 2 + 2 + 3 + 1 + 5);           /* header already parsed */

    /* volume control */
    for (i = 0; i < (acmod ? 1 : 2); i++) {
        br_skip(gb, 5);                                         /* dialnorm */
        if (br_get1(gb)) br_skip(gb, 8);                        /* compr */
    }
    /* dependent stream channel map */
    if (s->info.strmtyp == 1) {
        if (br_get1(gb)) br_skip(gb, 16);
    }
    /* mixing metadata */
    if (br_get1(gb)) {
        if (acmod > 2) {
            br_skip(gb, 2);                                     /* dmixmod */
            if (acmod & 1) {
                br_skip(gb, 3);                                 /* ltrtcmixlev */
                s->center_mix_level = (int)br_get(gb, 3);       /* lorocmixlev */
            }
            if (acmod & 4) {
                br_skip(gb, 3);                                 /* ltrtsurmixlev */
                s->surround_mix_level = (int)br_get(gb, 3);     /* lorosurmixlev */
                if (s->surround_mix_level < 3) s->surround_mix_level = 3;
            }
        }
        if (s->info.lfeon && br_get1(gb)) br_skip(gb, 5);       /* lfemixlevcod */
        if (s->info.strmtyp == 0) {
            for (i = 0; i < (acmod ? 1 : 2); i++)
                if (br_get1(gb)) br_skip(gb, 6);                /* pgmscl */
            if (br_get1(gb)) br_skip(gb, 6);                    /* extpgmscl */
            switch (br_get(gb, 2)) {                            /* mixdef */
            case 1: br_skip(gb, 5); break;
            case 2: br_skip(gb, 12); break;
            case 3: { int n = ((int)br_get(gb, 5) + 2) << 3; br_skip(gb, n); break; }
            }
            if (acmod < 2) {
                for (i = 0; i < (acmod ? 1 : 2); i++)
                    if (br_get1(gb)) br_skip(gb, 14);           /* panmean + paninfo */
            }
            if (br_get1(gb)) {                                  /* frmmixcfginfoe */
                for (i = 0; i < s->info.num_blocks; i++)
                    if (s->info.num_blocks == 1 || br_get1(gb)) br_skip(gb, 5);
            }
        }
    }
    /* informational metadata */
    if (br_get1(gb)) {
        br_skip(gb, 3 + 2);                                     /* bsmod, copyrightb, origbs */
        if (acmod == 2) br_skip(gb, 4);                         /* dsurmod, dheadphonmod */
        if (acmod >= 6) br_skip(gb, 2);                         /* dsurexmod */
        for (i = 0; i < (acmod ? 1 : 2); i++)
            if (br_get1(gb)) br_skip(gb, 8);                    /* mixlevel, roomtyp, adconvtyp */
        br_skip(gb, 1);                                         /* sourcefscod (non reduced rates) */
    }
    if (s->info.strmtyp == 0 && s->info.num_blocks != 6) br_skip(gb, 1);   /* convsync */
    if (s->info.strmtyp == 2 && (s->info.num_blocks == 6 || br_get1(gb))) br_skip(gb, 6);  /* frmsizecod */
    /* additional bitstream info */
    addbs = br_get1(gb);
    if (addbs) {
        int addbsil = (int)br_get(gb, 6);
        br_skip(gb, 8 * (addbsil + 1));
    }
    return gb->err ? -1 : 0;
}

static int parse_audfrm(eac3_dec_t *s, br_t *gb)
{
    int i, blk, ch;
    int ac3_exponent_strategy, parse_aht_info, parse_spx_atten_data, parse_transient_proc_info;
    int num_cpl_blocks, nb = s->info.num_blocks, acmod = s->info.acmod;

    if (nb == 6) {
        ac3_exponent_strategy = br_get1(gb);
        parse_aht_info = br_get1(gb);
    } else {
        ac3_exponent_strategy = 1;
        parse_aht_info = 0;
    }
    s->snr_offset_strategy = (int)br_get(gb, 2);
    parse_transient_proc_info = br_get1(gb);
    s->block_switch_syntax = br_get1(gb);
    if (!s->block_switch_syntax) memset(s->block_switch, 0, sizeof(s->block_switch));
    s->dither_flag_syntax = br_get1(gb);
    if (!s->dither_flag_syntax)
        for (ch = 1; ch <= s->fbw_channels; ch++) s->dither_flag[ch] = 1;
    s->dither_flag[CPL_CH] = s->dither_flag[s->lfe_ch] = 0;
    s->bit_allocation_syntax = br_get1(gb);
    if (!s->bit_allocation_syntax) {
        s->slow_decay = eac3_ac3_slow_decay_tab[2];
        s->fast_decay = eac3_ac3_fast_decay_tab[1];
        s->slow_gain  = eac3_ac3_slow_gain_tab[1];
        s->db_per_bit = eac3_ac3_db_per_bit_tab[2];
        s->floor_     = eac3_ac3_floor_tab[7];
    }
    s->fast_gain_syntax = br_get1(gb);
    s->dba_syntax = br_get1(gb);
    s->skip_syntax = br_get1(gb);
    parse_spx_atten_data = br_get1(gb);

    /* coupling strategy occurrence and coupling use per block */
    num_cpl_blocks = 0;
    if (acmod > 1) {
        for (blk = 0; blk < nb; blk++) {
            s->cpl_strategy_exists[blk] = (!blk || br_get1(gb));
            if (s->cpl_strategy_exists[blk]) s->cpl_in_use[blk] = br_get1(gb);
            else s->cpl_in_use[blk] = s->cpl_in_use[blk - 1];
            num_cpl_blocks += s->cpl_in_use[blk];
        }
    } else {
        memset(s->cpl_in_use, 0, sizeof(s->cpl_in_use));
        for (blk = 0; blk < nb; blk++) s->cpl_strategy_exists[blk] = 0;
    }

    /* exponent strategy data */
    if (ac3_exponent_strategy) {
        for (blk = 0; blk < nb; blk++)
            for (ch = !s->cpl_in_use[blk]; ch <= s->fbw_channels; ch++)
                s->exp_strategy[blk][ch] = (uint8_t)br_get(gb, 2);
    } else {
        for (ch = !((acmod > 1) && num_cpl_blocks); ch <= s->fbw_channels; ch++) {
            int frmchexpstr = (int)br_get(gb, 5);
            for (blk = 0; blk < 6; blk++)
                s->exp_strategy[blk][ch] = eac3_frm_expstr[frmchexpstr][blk];
        }
    }
    if (s->info.lfeon)
        for (blk = 0; blk < nb; blk++) s->exp_strategy[blk][s->lfe_ch] = (uint8_t)br_get1(gb);
    /* converter exponent strategy */
    if (s->info.strmtyp == 0 && (nb == 6 || br_get1(gb))) br_skip(gb, 5 * s->fbw_channels);

    /* AHT usage */
    if (parse_aht_info) {
        s->channel_uses_aht[CPL_CH] = 0;
        for (ch = (num_cpl_blocks != 6); ch <= s->channels; ch++) {
            int use_aht = 1;
            for (blk = 1; blk < 6; blk++) {
                if (s->exp_strategy[blk][ch] != EXP_REUSE || (!ch && s->cpl_strategy_exists[blk])) {
                    use_aht = 0;
                    break;
                }
            }
            s->channel_uses_aht[ch] = use_aht && br_get1(gb);
        }
    } else {
        memset(s->channel_uses_aht, 0, sizeof(s->channel_uses_aht));
    }

    /* per-frame SNR offset */
    if (!s->snr_offset_strategy) {
        int csnroffst = ((int)br_get(gb, 6) - 15) << 4;
        int snroffst = (csnroffst + (int)br_get(gb, 4)) << 2;
        for (ch = 0; ch <= s->channels; ch++) s->snr_offset[ch] = snroffst;
    }

    /* transient pre-noise processing data (ignored) */
    if (parse_transient_proc_info) {
        for (ch = 1; ch <= s->fbw_channels; ch++)
            if (br_get1(gb)) br_skip(gb, 10 + 8);
    }

    /* spectral extension attenuation data */
    for (ch = 1; ch <= s->fbw_channels; ch++) {
        if (parse_spx_atten_data && br_get1(gb)) s->spx_atten_code[ch] = (int)br_get(gb, 5);
        else s->spx_atten_code[ch] = -1;
    }

    /* block start information */
    if (nb > 1 && br_get1(gb)) {
        int v = s->frame_size - 2, lg = 0;
        while (v > 1) { v >>= 1; lg++; }
        br_skip(gb, (nb - 1) * (4 + lg));
    }

    for (ch = 1; ch <= s->fbw_channels; ch++) {
        s->first_spx_coords[ch] = 1;
        s->first_cpl_coords[ch] = 1;
    }
    s->first_cpl_leak = 1;
    (void)i;
    return gb->err ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* bit allocation                                                      */
/* ------------------------------------------------------------------ */
static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

static int calc_lowcomp1(int a, int b0, int b1, int c)
{
    if ((b0 + 256) == b1) a = c;
    else if (b0 > b1) a = imax(a - 64, 0);
    return a;
}

static int calc_lowcomp(int a, int b0, int b1, int bin)
{
    if (bin < 7) return calc_lowcomp1(a, b0, b1, 384);
    if (bin < 20) return calc_lowcomp1(a, b0, b1, 320);
    return imax(a - 128, 0);
}

static void bit_alloc_calc_psd(const int8_t *exp, int start, int end, int16_t *psd, int16_t *band_psd)
{
    int bin, band;
    for (bin = start; bin < end; bin++) psd[bin] = (int16_t)(3072 - (exp[bin] << 7));
    for (bin = start; bin < imin(end, 28); bin++) band_psd[bin] = psd[bin];
    if (bin >= end) return;
    band = eac3_ac3_bin_to_band_tab[bin];
    do {
        int v = psd[bin++];
        int band_end = imin(eac3_ac3_band_start_tab[band + 1], end);
        for (; bin < band_end; bin++) {
            int max = imax(v, psd[bin]);
            int adr = imin(max - ((v + psd[bin] + 1) >> 1), 255);
            v = max + ac3_log_add_tab[adr];
        }
        band_psd[band++] = (int16_t)v;
    } while (end > eac3_ac3_band_start_tab[band]);
}

static int bit_alloc_calc_mask(eac3_dec_t *s, int16_t *band_psd, int start, int end, int fast_gain,
                               int is_lfe, int dba_mode, int dba_nsegs, const uint8_t *dba_offsets,
                               const uint8_t *dba_lengths, const uint8_t *dba_values, int16_t *mask)
{
    int16_t excite[50];
    int band, band_start, band_end, begin, end1;
    int lowcomp, fastleak = 0, slowleak = 0;

    if (end <= 0) return -1;
    band_start = eac3_ac3_bin_to_band_tab[start];
    band_end   = eac3_ac3_bin_to_band_tab[end - 1] + 1;

    if (band_start == 0) {
        lowcomp = 0;
        lowcomp = calc_lowcomp1(lowcomp, band_psd[0], band_psd[1], 384);
        excite[0] = (int16_t)(band_psd[0] - fast_gain - lowcomp);
        lowcomp = calc_lowcomp1(lowcomp, band_psd[1], band_psd[2], 384);
        excite[1] = (int16_t)(band_psd[1] - fast_gain - lowcomp);
        begin = 7;
        for (band = 2; band < 7; band++) {
            if (!(is_lfe && band == 6))
                lowcomp = calc_lowcomp1(lowcomp, band_psd[band], band_psd[band + 1], 384);
            fastleak = band_psd[band] - fast_gain;
            slowleak = band_psd[band] - s->slow_gain;
            excite[band] = (int16_t)(fastleak - lowcomp);
            if (!(is_lfe && band == 6)) {
                if (band_psd[band] <= band_psd[band + 1]) {
                    begin = band + 1;
                    break;
                }
            }
        }
        end1 = imin(band_end, 22);
        for (band = begin; band < end1; band++) {
            if (!(is_lfe && band == 6))
                lowcomp = calc_lowcomp(lowcomp, band_psd[band], band_psd[band + 1], band);
            fastleak = imax(fastleak - s->fast_decay, band_psd[band] - fast_gain);
            slowleak = imax(slowleak - s->slow_decay, band_psd[band] - s->slow_gain);
            excite[band] = (int16_t)imax(fastleak - lowcomp, slowleak);
        }
        begin = 22;
    } else {
        begin = band_start;
        fastleak = (s->cpl_fast_leak << 8) + 768;
        slowleak = (s->cpl_slow_leak << 8) + 768;
    }

    for (band = begin; band < band_end; band++) {
        fastleak = imax(fastleak - s->fast_decay, band_psd[band] - fast_gain);
        slowleak = imax(slowleak - s->slow_decay, band_psd[band] - s->slow_gain);
        excite[band] = (int16_t)imax(fastleak, slowleak);
    }

    for (band = band_start; band < band_end; band++) {
        int tmp = s->db_per_bit - band_psd[band];
        if (tmp > 0) excite[band] = (int16_t)(excite[band] + (tmp >> 2));
        mask[band] = (int16_t)imax(ac3_hearing_threshold_tab[band][s->sr_code], excite[band]);
    }

    if (dba_mode == DBA_REUSE || dba_mode == DBA_NEW) {
        int i, seg, delta;
        if (dba_nsegs > 8) return -1;
        band = band_start;
        for (seg = 0; seg < dba_nsegs; seg++) {
            band += dba_offsets[seg];
            if (band >= 50 || dba_lengths[seg] > 50 - band) return -1;
            if (dba_values[seg] >= 4) delta = (dba_values[seg] - 3) * 128;
            else delta = (dba_values[seg] - 4) * 128;
            for (i = 0; i < dba_lengths[seg]; i++) { mask[band] = (int16_t)(mask[band] + delta); band++; }
        }
    }
    return 0;
}

static void bit_alloc_calc_bap(const int16_t *mask, const int16_t *psd, int start, int end,
                               int snr_offset, int floor_, const uint8_t *bap_tab, uint8_t *bap)
{
    int bin, band, band_end;
    if (snr_offset == -960) {
        memset(bap, 0, 256);
        return;
    }
    for (bin = start; bin < imin(end, 28); bin++) {
        int m = (imax(mask[bin] - snr_offset - floor_, 0) & 0x1FE0) + floor_;
        int address = (psd[bin] - m) >> 5;
        address = address < 0 ? 0 : (address > 63 ? 63 : address);
        bap[bin] = bap_tab[address];
    }
    if (bin >= end) return;
    band = eac3_ac3_bin_to_band_tab[bin];
    do {
        int m = (imax(mask[band] - snr_offset - floor_, 0) & 0x1FE0) + floor_;
        band_end = eac3_ac3_band_start_tab[++band];
        band_end = imin(band_end, end);
        for (; bin < band_end; bin++) {
            int address = (psd[bin] - m) >> 5;
            address = address < 0 ? 0 : (address > 63 ? 63 : address);
            bap[bin] = bap_tab[address];
        }
    } while (end > band_end);
}

/* ------------------------------------------------------------------ */
/* exponents                                                           */
/* ------------------------------------------------------------------ */
static int decode_exponents(br_t *gb, int exp_strategy, int ngrps, int absexp, int8_t *dexps, int room)
{
    int i, j, grp, group_size;
    int dexp[100 * 3 + 6];
    int expacc, prevexp;

    group_size = exp_strategy + (exp_strategy == EXP_D45);
    if (ngrps * 3 > (int)(sizeof(dexp) / sizeof(dexp[0])) || ngrps * 3 * group_size > room) return -1;
    for (grp = 0, i = 0; grp < ngrps; grp++) {
        expacc = (int)br_get(gb, 7);
        if (expacc >= 125) return -1;
        dexp[i++] = g_ungroup7[expacc][0];
        dexp[i++] = g_ungroup7[expacc][1];
        dexp[i++] = g_ungroup7[expacc][2];
    }
    prevexp = absexp;
    for (i = 0, j = 0; i < ngrps * 3; i++) {
        prevexp += dexp[i] - 2;
        if ((unsigned)prevexp > 24U) return -1;
        switch (group_size) {
        case 4: dexps[j++] = (int8_t)prevexp; dexps[j++] = (int8_t)prevexp; /* fall through */
        case 2: dexps[j++] = (int8_t)prevexp; /* fall through */
        case 1: dexps[j++] = (int8_t)prevexp;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* band structure                                                      */
/* ------------------------------------------------------------------ */
static void decode_band_structure(br_t *gb, int blk, int start_subband, int end_subband,
                                  const uint8_t *default_band_struct, int *num_bands,
                                  uint8_t *band_sizes, uint8_t *band_struct, int band_struct_size)
{
    int subbnd, bnd, n_subbands, n_bands;
    uint8_t bnd_sz[22];

    n_subbands = end_subband - start_subband;
    if (!blk) memcpy(band_struct, default_band_struct, band_struct_size);
    band_struct += start_subband + 1;
    if (br_get1(gb))
        for (subbnd = 0; subbnd < n_subbands - 1; subbnd++) band_struct[subbnd] = (uint8_t)br_get1(gb);

    n_bands = n_subbands;
    bnd_sz[0] = 12;
    for (bnd = 0, subbnd = 1; subbnd < n_subbands; subbnd++) {
        if (band_struct[subbnd - 1]) {
            n_bands--;
            bnd_sz[bnd] = (uint8_t)(bnd_sz[bnd] + 12);
        } else {
            bnd_sz[++bnd] = 12;
        }
    }
    if (num_bands) *num_bands = n_bands;
    if (band_sizes) memcpy(band_sizes, bnd_sz, n_bands);
}

/* ------------------------------------------------------------------ */
/* spectral extension                                                  */
/* ------------------------------------------------------------------ */
static int spx_strategy(eac3_dec_t *s, br_t *gb, int blk)
{
    int dst_start_freq, src_start_freq, dst_end_freq, start_subband, end_subband, ch;

    if (s->info.acmod == 1) {
        s->channel_uses_spx[1] = 1;
    } else {
        unsigned uses = br_get(gb, s->fbw_channels);
        for (ch = s->fbw_channels; ch >= 1; --ch) {
            s->channel_uses_spx[ch] = (int)(uses & 1);
            uses >>= 1;
        }
    }
    dst_start_freq = (int)br_get(gb, 2);
    start_subband = (int)br_get(gb, 3) + 2;
    if (start_subband > 7) start_subband += start_subband - 7;
    end_subband = (int)br_get(gb, 3) + 5;
    if (end_subband > 7) end_subband += end_subband - 7;
    dst_start_freq = dst_start_freq * 12 + 25;
    src_start_freq = start_subband * 12 + 25;
    dst_end_freq = end_subband * 12 + 25;
    if (start_subband >= end_subband) return -1;
    if (dst_start_freq >= src_start_freq) return -1;
    s->spx_dst_start_freq = dst_start_freq;
    s->spx_src_start_freq = src_start_freq;
    s->spx_dst_end_freq = dst_end_freq;
    decode_band_structure(gb, blk, start_subband, end_subband, eac3_default_spx_band_struct,
                          &s->num_spx_bands, s->spx_band_sizes, s->spx_band_struct,
                          (int)sizeof(s->spx_band_struct));
    return gb->err ? -1 : 0;
}

static void spx_coordinates(eac3_dec_t *s, br_t *gb)
{
    int ch, bnd;
    for (ch = 1; ch <= s->fbw_channels; ch++) {
        if (s->channel_uses_spx[ch]) {
            if (s->first_spx_coords[ch] || br_get1(gb)) {
                float spx_blend;
                int bin, master_spx_coord;
                s->first_spx_coords[ch] = 0;
                spx_blend = (float)br_get(gb, 5) * (1.0f / 32);
                master_spx_coord = (int)br_get(gb, 2) * 3;
                bin = s->spx_src_start_freq;
                for (bnd = 0; bnd < s->num_spx_bands; bnd++) {
                    int bandsize = s->spx_band_sizes[bnd];
                    int spx_coord_exp, spx_coord_mant;
                    float nratio, sblend, nblend, spx_coord;

                    nratio = ((float)(bin + (bandsize >> 1)) / s->spx_dst_end_freq) - spx_blend;
                    nratio = nratio < 0.0f ? 0.0f : (nratio > 1.0f ? 1.0f : nratio);
                    nblend = sqrtf(3.0f * nratio);
                    sblend = sqrtf(1.0f - nratio);
                    bin += bandsize;

                    spx_coord_exp = (int)br_get(gb, 4);
                    spx_coord_mant = (int)br_get(gb, 2);
                    if (spx_coord_exp == 15) spx_coord_mant <<= 1;
                    else spx_coord_mant += 4;
                    spx_coord_mant <<= (25 - spx_coord_exp - master_spx_coord);
                    spx_coord = (float)spx_coord_mant * (1.0f / (1 << 23));
                    s->spx_noise_blend[ch][bnd]  = nblend * spx_coord;
                    s->spx_signal_blend[ch][bnd] = sblend * spx_coord;
                }
            }
        } else {
            s->first_spx_coords[ch] = 1;
        }
    }
}

static void apply_spectral_extension(eac3_dec_t *s)
{
    int bin, bnd, ch, i;
    uint8_t wrapflag[SPX_MAX_BANDS] = { 1, 0, }, num_copy_sections, copy_sizes[SPX_MAX_BANDS + 2];
    float rms_energy[SPX_MAX_BANDS];

    bin = s->spx_dst_start_freq;
    num_copy_sections = 0;
    for (bnd = 0; bnd < s->num_spx_bands; bnd++) {
        int copysize;
        int bandsize = s->spx_band_sizes[bnd];
        if (bin + bandsize > s->spx_src_start_freq) {
            copy_sizes[num_copy_sections++] = (uint8_t)(bin - s->spx_dst_start_freq);
            bin = s->spx_dst_start_freq;
            wrapflag[bnd] = 1;
        }
        for (i = 0; i < bandsize; i += copysize) {
            if (bin == s->spx_src_start_freq) {
                copy_sizes[num_copy_sections++] = (uint8_t)(bin - s->spx_dst_start_freq);
                bin = s->spx_dst_start_freq;
            }
            copysize = imin(bandsize - i, s->spx_src_start_freq - bin);
            bin += copysize;
        }
    }
    copy_sizes[num_copy_sections++] = (uint8_t)(bin - s->spx_dst_start_freq);

    for (ch = 1; ch <= s->fbw_channels; ch++) {
        if (!s->channel_uses_spx[ch]) continue;

        bin = s->spx_src_start_freq;
        for (i = 0; i < num_copy_sections; i++) {
            memcpy(&s->tcoeffs[ch][bin], &s->tcoeffs[ch][s->spx_dst_start_freq], copy_sizes[i] * sizeof(float));
            bin += copy_sizes[i];
        }

        bin = s->spx_src_start_freq;
        for (bnd = 0; bnd < s->num_spx_bands; bnd++) {
            int bandsize = s->spx_band_sizes[bnd];
            float accum = 0.0f;
            for (i = 0; i < bandsize; i++) {
                float coeff = s->tcoeffs[ch][bin++];
                accum += coeff * coeff;
            }
            rms_energy[bnd] = sqrtf(accum / bandsize);
        }

        if (s->spx_atten_code[ch] >= 0) {
            const float *atten_tab = eac3_spx_atten_tab[s->spx_atten_code[ch]];
            bin = s->spx_src_start_freq - 2;
            for (bnd = 0; bnd < s->num_spx_bands; bnd++) {
                if (wrapflag[bnd]) {
                    float *coeffs = &s->tcoeffs[ch][bin];
                    coeffs[0] *= atten_tab[0];
                    coeffs[1] *= atten_tab[1];
                    coeffs[2] *= atten_tab[2];
                    coeffs[3] *= atten_tab[1];
                    coeffs[4] *= atten_tab[0];
                }
                bin += s->spx_band_sizes[bnd];
            }
        }

        bin = s->spx_src_start_freq;
        for (bnd = 0; bnd < s->num_spx_bands; bnd++) {
            float nscale = s->spx_noise_blend[ch][bnd] * rms_energy[bnd] * (1.0f / -2147483648.0f);
            float sscale = s->spx_signal_blend[ch][bnd];
            for (i = 0; i < s->spx_band_sizes[bnd]; i++) {
                float noise = nscale * (float)(int32_t)lfg_get(s);
                s->tcoeffs[ch][bin] *= sscale;
                s->tcoeffs[ch][bin++] += noise;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* coupling                                                            */
/* ------------------------------------------------------------------ */
static int coupling_strategy(eac3_dec_t *s, br_t *gb, int blk, uint8_t *bit_alloc_stages)
{
    int ch, fbw = s->fbw_channels;

    memset(bit_alloc_stages, 3, MAXCH);
    if (s->cpl_in_use[blk]) {
        int cpl_start_subband, cpl_end_subband;
        if (s->info.acmod < 2) return -1;
        if (br_get1(gb)) return -2;                     /* enhanced coupling: unsupported */
        if (s->info.acmod == 2) {
            s->channel_in_cpl[1] = 1;
            s->channel_in_cpl[2] = 1;
        } else {
            for (ch = 1; ch <= fbw; ch++) s->channel_in_cpl[ch] = br_get1(gb);
        }
        if (s->info.acmod == 2) s->phase_flags_in_use = br_get1(gb);
        cpl_start_subband = (int)br_get(gb, 4);
        cpl_end_subband = s->spx_in_use ? (s->spx_src_start_freq - 37) / 12 : (int)br_get(gb, 4) + 3;
        if (cpl_start_subband >= cpl_end_subband) return -1;
        s->start_freq[CPL_CH] = cpl_start_subband * 12 + 37;
        s->end_freq[CPL_CH]   = cpl_end_subband * 12 + 37;
        decode_band_structure(gb, blk, cpl_start_subband, cpl_end_subband, eac3_default_cpl_band_struct,
                              &s->num_cpl_bands, s->cpl_band_sizes, s->cpl_band_struct,
                              (int)sizeof(s->cpl_band_struct));
    } else {
        for (ch = 1; ch <= fbw; ch++) {
            s->channel_in_cpl[ch] = 0;
            s->first_cpl_coords[ch] = 1;
        }
        s->first_cpl_leak = 1;
        s->phase_flags_in_use = 0;
    }
    return gb->err ? -1 : 0;
}

static int coupling_coordinates(eac3_dec_t *s, br_t *gb, int blk)
{
    int ch, bnd, cpl_coords_exist = 0;
    for (ch = 1; ch <= s->fbw_channels; ch++) {
        if (s->channel_in_cpl[ch]) {
            if (s->first_cpl_coords[ch] || br_get1(gb)) {
                int master_cpl_coord, cpl_coord_exp, cpl_coord_mant;
                s->first_cpl_coords[ch] = 0;
                cpl_coords_exist = 1;
                master_cpl_coord = 3 * (int)br_get(gb, 2);
                for (bnd = 0; bnd < s->num_cpl_bands; bnd++) {
                    int32_t c;
                    cpl_coord_exp = (int)br_get(gb, 4);
                    cpl_coord_mant = (int)br_get(gb, 4);
                    if (cpl_coord_exp == 15) c = cpl_coord_mant << 22;
                    else c = (cpl_coord_mant + 16) << 21;
                    c >>= (cpl_coord_exp + master_cpl_coord);
                    s->cpl_coords[ch][bnd] = (float)c * (1.0f / (1 << 23));
                }
            } else if (!blk) {
                return -1;
            }
        } else {
            s->first_cpl_coords[ch] = 1;
        }
    }
    if (s->info.acmod == 2 && cpl_coords_exist) {
        for (bnd = 0; bnd < s->num_cpl_bands; bnd++)
            s->phase_flags[bnd] = (uint8_t)(s->phase_flags_in_use ? br_get1(gb) : 0);
    }
    return gb->err ? -1 : 0;
}

static void calc_transform_coeffs_cpl(eac3_dec_t *s)
{
    int bin, band, ch;
    bin = s->start_freq[CPL_CH];
    for (band = 0; band < s->num_cpl_bands; band++) {
        int band_start = bin;
        int band_end = bin + s->cpl_band_sizes[band];
        for (ch = 1; ch <= s->fbw_channels; ch++) {
            if (s->channel_in_cpl[ch]) {
                float cpl_coord = s->cpl_coords[ch][band];
                for (bin = band_start; bin < band_end; bin++)
                    s->coeffs[ch][bin] = s->coeffs[CPL_CH][bin] * cpl_coord;
                if (ch == 2 && s->phase_flags[band])
                    for (bin = band_start; bin < band_end; bin++) s->coeffs[2][bin] = -s->coeffs[2][bin];
            }
        }
        bin = band_end;
    }
}

/* ------------------------------------------------------------------ */
/* mantissas                                                           */
/* ------------------------------------------------------------------ */
typedef struct {
    int b1_mant[2], b2_mant[2], b4_mant;
    int b1, b2, b4;
} mant_groups;

#define MANT_NORM (1.0f / (float)(1 << 23))       /* mantissa integer -> fraction in (-1,1) */

static void decode_transform_coeffs_ch(eac3_dec_t *s, br_t *gb, int ch, mant_groups *m)
{
    int start_freq = s->start_freq[ch], end_freq = s->end_freq[ch];
    const uint8_t *baps = s->bap[ch];
    const int8_t *exps = s->dexps[ch];
    float *coeffs = s->coeffs[ch];
    int dither = (ch == CPL_CH) || s->dither_flag[ch];
    int freq;

    for (freq = start_freq; freq < end_freq; freq++) {
        int bap = baps[freq];
        int mantissa;
        switch (bap) {
        case 0:
            if (dither) mantissa = (int)((((lfg_get(s) >> 8) * 181) >> 8)) - 5931008;
            else mantissa = 0;
            break;
        case 1:
            if (m->b1) { m->b1--; mantissa = m->b1_mant[m->b1]; }
            else {
                int bits = (int)br_get(gb, 5);
                mantissa = g_bap1_mant[bits][0];
                m->b1_mant[1] = g_bap1_mant[bits][1];
                m->b1_mant[0] = g_bap1_mant[bits][2];
                m->b1 = 2;
            }
            break;
        case 2:
            if (m->b2) { m->b2--; mantissa = m->b2_mant[m->b2]; }
            else {
                int bits = (int)br_get(gb, 7);
                mantissa = g_bap2_mant[bits][0];
                m->b2_mant[1] = g_bap2_mant[bits][1];
                m->b2_mant[0] = g_bap2_mant[bits][2];
                m->b2 = 2;
            }
            break;
        case 3:
            mantissa = g_bap3_mant[br_get(gb, 3)];
            break;
        case 4:
            if (m->b4) { m->b4 = 0; mantissa = m->b4_mant; }
            else {
                int bits = (int)br_get(gb, 7);
                mantissa = g_bap4_mant[bits][0];
                m->b4_mant = g_bap4_mant[bits][1];
                m->b4 = 1;
            }
            break;
        case 5:
            mantissa = g_bap5_mant[br_get(gb, 4)];
            break;
        default: {
            int nb;
            if (bap > 15) bap = 15;
            nb = eac3_ac3_quantization_tab[bap];
            mantissa = (int)((unsigned)br_getsigned(gb, nb) << (24 - nb));
            /* br_getsigned returns the signed value; shift keeps 2^23 full scale */
            break;
        }
        }
        coeffs[freq] = (float)mantissa * MANT_NORM * g_scale[exps[freq]];
    }
}

/* ---------------- AHT ---------------- */
#define COEFF_0 10273905LL
#define COEFF_1 11863283LL
#define COEFF_2  3070444LL

static void idct6(int32_t pre_mant[6])
{
    int32_t tmp;
    int32_t even0, even1, even2, odd0, odd1, odd2;

    odd1 = pre_mant[1] - pre_mant[3] - pre_mant[5];
    even2 = (int32_t)(((int64_t)pre_mant[2] * COEFF_0) >> 23);
    tmp   = (int32_t)(((int64_t)pre_mant[4] * COEFF_1) >> 23);
    odd0  = (int32_t)(((int64_t)(pre_mant[1] + pre_mant[5]) * COEFF_2) >> 23);

    even0 = pre_mant[0] + (tmp >> 1);
    even1 = pre_mant[0] - tmp;

    tmp = even0;
    even0 = tmp + even2;
    even2 = tmp - even2;

    tmp = odd0;
    odd0 = tmp + pre_mant[1] + pre_mant[3];
    odd2 = tmp + pre_mant[5] - pre_mant[3];

    pre_mant[0] = even0 + odd0;
    pre_mant[1] = even1 + odd1;
    pre_mant[2] = even2 + odd2;
    pre_mant[3] = even2 - odd2;
    pre_mant[4] = even1 - odd1;
    pre_mant[5] = even0 - odd0;
}

static void decode_transform_coeffs_aht_ch(eac3_dec_t *s, br_t *gb, int ch)
{
    int bin, blk, gs;
    int end_bap, gaq_mode;
    int gaq_gain[256];

    gaq_mode = (int)br_get(gb, 2);
    end_bap = (gaq_mode < 2) ? 12 : 17;

    gs = 0;
    if (gaq_mode == 1 || gaq_mode == 2) {
        for (bin = s->start_freq[ch]; bin < s->end_freq[ch]; bin++)
            if (s->bap[ch][bin] > 7 && s->bap[ch][bin] < end_bap)
                gaq_gain[gs++] = br_get1(gb) << (gaq_mode - 1);
    } else if (gaq_mode == 3) {
        int gc = 2;
        for (bin = s->start_freq[ch]; bin < s->end_freq[ch]; bin++) {
            if (s->bap[ch][bin] > 7 && s->bap[ch][bin] < 17) {
                if (gc++ == 2) {
                    int group_code = (int)br_get(gb, 5);
                    if (group_code > 26) group_code = 26;
                    gaq_gain[gs++] = eac3_ac3_ungroup_3_in_5_bits_tab[group_code][0];
                    gaq_gain[gs++] = eac3_ac3_ungroup_3_in_5_bits_tab[group_code][1];
                    gaq_gain[gs++] = eac3_ac3_ungroup_3_in_5_bits_tab[group_code][2];
                    gc = 0;
                }
            }
        }
    }

    gs = 0;
    for (bin = s->start_freq[ch]; bin < s->end_freq[ch]; bin++) {
        int hebap = s->bap[ch][bin];
        int bits = eac3_bits_vs_hebap[hebap];
        if (!hebap) {
            for (blk = 0; blk < 6; blk++)
                s->pre_mantissa[ch][bin][blk] = (int32_t)(lfg_get(s) & 0x7FFFFF) - 0x400000;
        } else if (hebap < 8) {
            int v = (int)br_get(gb, bits);
            for (blk = 0; blk < 6; blk++)
                s->pre_mantissa[ch][bin][blk] = eac3_mantissa_vq[hebap][v][blk] * (1 << 8);
        } else {
            int gbits, log_gain;
            if (gaq_mode != 0 && hebap < end_bap) log_gain = gaq_gain[gs++];
            else log_gain = 0;
            gbits = bits - log_gain;

            for (blk = 0; blk < 6; blk++) {
                int mant = br_getsigned(gb, gbits);
                if (log_gain && mant == -(1 << (gbits - 1))) {
                    int b;
                    int mbits = bits - (2 - log_gain);
                    mant = br_getsigned(gb, mbits);
                    mant = (int)((unsigned)mant << (23 - (mbits - 1)));
                    if (mant >= 0) b = 1 << (23 - log_gain);
                    else b = eac3_gaq_remap_2_4_b[hebap - 8][log_gain - 1] * (1 << 8);
                    mant += (int)(((int64_t)eac3_gaq_remap_2_4_a[hebap - 8][log_gain - 1] * (int64_t)mant) >> 15) + b;
                } else {
                    mant *= (1 << (24 - bits));
                    if (!log_gain)
                        mant += (int)(((int64_t)eac3_gaq_remap_1[hebap - 8] * (int64_t)mant) >> 15);
                }
                s->pre_mantissa[ch][bin][blk] = mant;
            }
        }
        idct6(s->pre_mantissa[ch][bin]);
    }
}

static void decode_transform_coeffs_ch_any(eac3_dec_t *s, br_t *gb, int blk, int ch, mant_groups *m)
{
    if (!s->channel_uses_aht[ch]) {
        decode_transform_coeffs_ch(s, gb, ch, m);
    } else {
        int bin;
        if (!blk) decode_transform_coeffs_aht_ch(s, gb, ch);
        for (bin = s->start_freq[ch]; bin < s->end_freq[ch]; bin++)
            s->coeffs[ch][bin] = (float)s->pre_mantissa[ch][bin][blk] * MANT_NORM * g_scale[s->dexps[ch][bin]];
    }
}

static void decode_transform_coeffs(eac3_dec_t *s, br_t *gb, int blk)
{
    int ch, end, got_cplchan = 0;
    mant_groups m;
    m.b1 = m.b2 = m.b4 = 0;
    for (ch = 1; ch <= s->channels; ch++) {
        decode_transform_coeffs_ch_any(s, gb, blk, ch, &m);
        if (s->channel_in_cpl[ch]) {
            if (!got_cplchan) {
                decode_transform_coeffs_ch_any(s, gb, blk, CPL_CH, &m);
                calc_transform_coeffs_cpl(s);
                got_cplchan = 1;
            }
            end = s->end_freq[CPL_CH];
        } else {
            end = s->end_freq[ch];
        }
        do s->coeffs[ch][end] = 0.0f; while (++end < 256);
    }
    /* remove dithering from coupled channels without dither flag */
    for (ch = 1; ch <= s->fbw_channels; ch++) {
        if (!s->dither_flag[ch] && s->channel_in_cpl[ch]) {
            int i;
            for (i = s->start_freq[CPL_CH]; i < s->end_freq[CPL_CH]; i++)
                if (!s->bap[CPL_CH][i]) s->coeffs[ch][i] = 0.0f;
        }
    }
}

static void do_rematrixing(eac3_dec_t *s)
{
    int bnd, i, end, bndend;
    end = imin(s->end_freq[1], s->end_freq[2]);
    for (bnd = 0; bnd < s->num_rematrixing_bands; bnd++) {
        if (s->rematrixing_flags[bnd]) {
            bndend = imin(end, eac3_ac3_rematrix_band_tab[bnd + 1]);
            for (i = eac3_ac3_rematrix_band_tab[bnd]; i < bndend; i++) {
                float tmp0 = s->coeffs[1][i];
                s->coeffs[1][i] += s->coeffs[2][i];
                s->coeffs[2][i] = tmp0 - s->coeffs[2][i];
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* one audio block                                                     */
/* ------------------------------------------------------------------ */
#define COEFF_GAIN_K 2.0f   /* overall scale into the liba52 IMDCT (calibrated) */

static int decode_audio_block(eac3_dec_t *s, br_t *gb, int blk)
{
    int fbw = s->fbw_channels;
    int acmod = s->info.acmod;
    int i, bnd, seg, ch, ret;
    int cpl_in_use;
    uint8_t bit_alloc_stages[MAXCH];

    memset(bit_alloc_stages, 0, sizeof(bit_alloc_stages));

    /* block switch flags */
    if (s->block_switch_syntax)
        for (ch = 1; ch <= fbw; ch++) s->block_switch[ch] = br_get1(gb);

    /* dithering flags */
    if (s->dither_flag_syntax)
        for (ch = 1; ch <= fbw; ch++) s->dither_flag[ch] = br_get1(gb);

    /* dynamic range */
    i = !acmod;
    do {
        if (br_get1(gb)) {
            int range_bits = (int)br_get(gb, 8);
            s->dynamic_range[i] = g_dynrng[range_bits];
        } else if (blk == 0) {
            s->dynamic_range[i] = 1.0f;
        }
    } while (i--);

    /* spectral extension strategy */
    if (!blk || br_get1(gb)) {
        s->spx_in_use = br_get1(gb);
        if (s->spx_in_use) {
            if ((ret = spx_strategy(s, gb, blk)) < 0) return ret;
        }
    }
    if (!s->spx_in_use) {
        for (ch = 1; ch <= fbw; ch++) {
            s->channel_uses_spx[ch] = 0;
            s->first_spx_coords[ch] = 1;
        }
    }
    if (s->spx_in_use) spx_coordinates(s, gb);

    /* coupling strategy */
    if (s->cpl_strategy_exists[blk]) {
        if ((ret = coupling_strategy(s, gb, blk, bit_alloc_stages)) < 0) return ret;
    }
    cpl_in_use = s->cpl_in_use[blk];

    if (cpl_in_use) {
        if ((ret = coupling_coordinates(s, gb, blk)) < 0) return ret;
    }

    /* rematrixing */
    if (acmod == 2) {
        if (!blk || br_get1(gb)) {
            s->num_rematrixing_bands = 4;
            if (cpl_in_use && s->start_freq[CPL_CH] <= 61) {
                s->num_rematrixing_bands -= 1 + (s->start_freq[CPL_CH] == 37);
            } else if (s->spx_in_use && s->spx_src_start_freq <= 61) {
                s->num_rematrixing_bands--;
            }
            for (bnd = 0; bnd < s->num_rematrixing_bands; bnd++) s->rematrixing_flags[bnd] = br_get1(gb);
        }
    }

    /* exponent strategies */
    for (ch = !cpl_in_use; ch <= s->channels; ch++)
        if (s->exp_strategy[blk][ch] != EXP_REUSE) bit_alloc_stages[ch] = 3;

    /* channel bandwidth */
    for (ch = 1; ch <= fbw; ch++) {
        s->start_freq[ch] = 0;
        if (s->exp_strategy[blk][ch] != EXP_REUSE) {
            int group_size;
            int prev = s->end_freq[ch];
            if (s->channel_in_cpl[ch]) s->end_freq[ch] = s->start_freq[CPL_CH];
            else if (s->channel_uses_spx[ch]) s->end_freq[ch] = s->spx_src_start_freq;
            else {
                int bandwidth_code = (int)br_get(gb, 6);
                if (bandwidth_code > 60) return -1;
                s->end_freq[ch] = bandwidth_code * 3 + 73;
            }
            group_size = 3 << (s->exp_strategy[blk][ch] - 1);
            s->num_exp_groups[ch] = (s->end_freq[ch] + group_size - 4) / group_size;
            if (blk > 0 && s->end_freq[ch] != prev) memset(bit_alloc_stages, 3, MAXCH);
        }
    }
    if (cpl_in_use && s->exp_strategy[blk][CPL_CH] != EXP_REUSE) {
        s->num_exp_groups[CPL_CH] = (s->end_freq[CPL_CH] - s->start_freq[CPL_CH]) /
                                    (3 << (s->exp_strategy[blk][CPL_CH] - 1));
    }

    /* exponents */
    for (ch = !cpl_in_use; ch <= s->channels; ch++) {
        if (s->exp_strategy[blk][ch] != EXP_REUSE) {
            int first = s->start_freq[ch] + !!ch;
            s->dexps[ch][0] = (int8_t)(br_get(gb, 4) << !ch);
            if (decode_exponents(gb, s->exp_strategy[blk][ch], s->num_exp_groups[ch], s->dexps[ch][0],
                                 &s->dexps[ch][first], 280 - first))
                return -1;
            if (ch != CPL_CH && ch != s->lfe_ch) br_skip(gb, 2);      /* gainrng */
        }
    }
    if (gb->err) return -1;

    /* bit allocation information */
    if (s->bit_allocation_syntax) {
        if (br_get1(gb)) {
            s->slow_decay = eac3_ac3_slow_decay_tab[br_get(gb, 2)];
            s->fast_decay = eac3_ac3_fast_decay_tab[br_get(gb, 2)];
            s->slow_gain  = eac3_ac3_slow_gain_tab[br_get(gb, 2)];
            s->db_per_bit = eac3_ac3_db_per_bit_tab[br_get(gb, 2)];
            s->floor_     = eac3_ac3_floor_tab[br_get(gb, 3)];
            for (ch = !cpl_in_use; ch <= s->channels; ch++)
                bit_alloc_stages[ch] = (uint8_t)imax(bit_alloc_stages[ch], 2);
        }
    }

    /* SNR offsets and fast gains (block 0 only in E-AC-3) */
    if (!blk) {
        if (s->snr_offset_strategy && br_get1(gb)) {
            int snr = 0, csnr;
            csnr = ((int)br_get(gb, 6) - 15) << 4;
            for (i = ch = !cpl_in_use; ch <= s->channels; ch++) {
                if (ch == i || s->snr_offset_strategy == 2) snr = (csnr + (int)br_get(gb, 4)) << 2;
                if (blk && s->snr_offset[ch] != snr)
                    bit_alloc_stages[ch] = (uint8_t)imax(bit_alloc_stages[ch], 1);
                s->snr_offset[ch] = snr;
            }
        }
    }

    /* fast gain */
    if (s->fast_gain_syntax && br_get1(gb)) {
        for (ch = !cpl_in_use; ch <= s->channels; ch++) {
            int prev = s->fast_gain[ch];
            s->fast_gain[ch] = eac3_ac3_fast_gain_tab[br_get(gb, 3)];
            if (blk && prev != s->fast_gain[ch])
                bit_alloc_stages[ch] = (uint8_t)imax(bit_alloc_stages[ch], 2);
        }
    } else if (!blk) {
        for (ch = !cpl_in_use; ch <= s->channels; ch++) s->fast_gain[ch] = eac3_ac3_fast_gain_tab[4];
    }

    /* converter SNR offset */
    if (s->info.strmtyp == 0 && br_get1(gb)) br_skip(gb, 10);

    /* coupling leak */
    if (cpl_in_use) {
        if (s->first_cpl_leak || br_get1(gb)) {
            int fl = (int)br_get(gb, 3);
            int sl = (int)br_get(gb, 3);
            if (blk && (fl != s->cpl_fast_leak || sl != s->cpl_slow_leak))
                bit_alloc_stages[CPL_CH] = (uint8_t)imax(bit_alloc_stages[CPL_CH], 2);
            s->cpl_fast_leak = fl;
            s->cpl_slow_leak = sl;
        }
        s->first_cpl_leak = 0;
    }

    /* delta bit allocation */
    if (s->dba_syntax && br_get1(gb)) {
        for (ch = !cpl_in_use; ch <= fbw; ch++) {
            s->dba_mode[ch] = (int)br_get(gb, 2);
            if (s->dba_mode[ch] == DBA_RESERVED) return -1;
            bit_alloc_stages[ch] = (uint8_t)imax(bit_alloc_stages[ch], 2);
        }
        for (ch = !cpl_in_use; ch <= fbw; ch++) {
            if (s->dba_mode[ch] == DBA_NEW) {
                s->dba_nsegs[ch] = (int)br_get(gb, 3) + 1;
                for (seg = 0; seg < s->dba_nsegs[ch]; seg++) {
                    s->dba_offsets[ch][seg] = (uint8_t)br_get(gb, 5);
                    s->dba_lengths[ch][seg] = (uint8_t)br_get(gb, 4);
                    s->dba_values[ch][seg]  = (uint8_t)br_get(gb, 3);
                }
                bit_alloc_stages[ch] = (uint8_t)imax(bit_alloc_stages[ch], 2);
            }
        }
    } else if (blk == 0) {
        for (ch = 0; ch <= s->channels; ch++) s->dba_mode[ch] = DBA_NONE;
    }

    /* bit allocation */
    for (ch = !cpl_in_use; ch <= s->channels; ch++) {
        if (bit_alloc_stages[ch] > 2)
            bit_alloc_calc_psd(s->dexps[ch], s->start_freq[ch], s->end_freq[ch], s->psd[ch], s->band_psd[ch]);
        if (bit_alloc_stages[ch] > 1) {
            if (bit_alloc_calc_mask(s, s->band_psd[ch], s->start_freq[ch], s->end_freq[ch],
                                    s->fast_gain[ch], ch == s->lfe_ch, s->dba_mode[ch], s->dba_nsegs[ch],
                                    s->dba_offsets[ch], s->dba_lengths[ch], s->dba_values[ch], s->mask[ch]))
                return -1;
        }
        if (bit_alloc_stages[ch] > 0) {
            const uint8_t *bap_tab = s->channel_uses_aht[ch] ? eac3_hebap_tab : eac3_ac3_bap_tab;
            bit_alloc_calc_bap(s->mask[ch], s->psd[ch], s->start_freq[ch], s->end_freq[ch],
                               s->snr_offset[ch], s->floor_, bap_tab, s->bap[ch]);
        }
    }

    /* unused dummy data */
    if (s->skip_syntax && br_get1(gb)) {
        int skipl = (int)br_get(gb, 9);
        br_skip(gb, 8 * skipl);
    }
    if (gb->err) return -1;

    /* coefficients */
    decode_transform_coeffs(s, gb, blk);
    if (gb->err) return -1;

    if (acmod == 2) do_rematrixing(s);

    /* gain (headroom + dynamic range) and copy */
    for (ch = 1; ch <= s->channels; ch++) {
        int audio_channel = 0;
        float gain;
        if (acmod == 0 && ch <= 2) audio_channel = 2 - ch;
        gain = s->opt_drc ? s->dynamic_range[audio_channel] : 1.0f;
        gain *= COEFF_GAIN_K;
        for (i = 0; i < 256; i++) s->tcoeffs[ch][i] = s->coeffs[ch][i] * gain;
    }

    if (s->spx_in_use) apply_spectral_extension(s);

    /* inverse transform */
    for (ch = 1; ch <= s->channels; ch++) {
        memcpy(s->pcm[ch], s->tcoeffs[ch], 256 * sizeof(float));
        if (s->block_switch[ch]) a52_imdct_256(s->pcm[ch], s->delay[ch], 0.0f);
        else                     a52_imdct_512(s->pcm[ch], s->delay[ch], 0.0f);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* mixing / output order                                               */
/* ------------------------------------------------------------------ */
/* decoding-order fbw index (1-based) of the L,R,C,surround channels */
static void channel_roles(int acmod, int *L, int *R, int *C, int *Ls, int *Rs, int *S, int *M)
{
    *L = *R = *C = *Ls = *Rs = *S = *M = 0;
    switch (acmod) {
    case 0: *L = 1; *R = 2; break;                              /* dual mono: Ch1 Ch2 as L R */
    case 1: *M = 1; break;
    case 2: *L = 1; *R = 2; break;
    case 3: *L = 1; *C = 2; *R = 3; break;
    case 4: *L = 1; *R = 2; *S = 3; break;
    case 5: *L = 1; *C = 2; *R = 3; *S = 4; break;
    case 6: *L = 1; *R = 2; *Ls = 3; *Rs = 4; break;
    case 7: *L = 1; *C = 2; *R = 3; *Ls = 4; *Rs = 5; break;
    }
}

/* source channel list (1-based decoding indices, lfe_ch for LFE) in WAV order */
static int wav_order(const eac3_dec_t *s, int *order)
{
    int acmod = s->info.acmod, n = 0, lfe = s->info.lfeon ? s->lfe_ch : 0;
    switch (acmod) {
    case 0: order[n++] = 1; order[n++] = 2; if (lfe) order[n++] = lfe; break;
    case 1: order[n++] = 1; if (lfe) order[n++] = lfe; break;
    case 2: order[n++] = 1; order[n++] = 2; if (lfe) order[n++] = lfe; break;
    case 3: order[n++] = 1; order[n++] = 3; order[n++] = 2; if (lfe) order[n++] = lfe; break;
    case 4: order[n++] = 1; order[n++] = 2; if (lfe) order[n++] = lfe; order[n++] = 3; break;
    case 5: order[n++] = 1; order[n++] = 3; order[n++] = 2; if (lfe) order[n++] = lfe; order[n++] = 4; break;
    case 6: order[n++] = 1; order[n++] = 2; if (lfe) order[n++] = lfe; order[n++] = 3; order[n++] = 4; break;
    case 7: order[n++] = 1; order[n++] = 3; order[n++] = 2; if (lfe) order[n++] = lfe; order[n++] = 4; order[n++] = 5; break;
    }
    return n;
}

static void emit_block(eac3_dec_t *s, float *out, int nout)
{
    int i, c;
    int downmix = s->opt_downmix;
    int nin = s->channels;

    if (s->opt_coded_order) {
        for (c = 0; c < nin; c++)
            for (i = 0; i < 256; i++) out[i * nout + c] = s->pcm[c + 1][i];
        return;
    }
    if (!(downmix > 0 && downmix < nin && (downmix == 1 || downmix == 2 || downmix == 4))) {
        int order[8];
        int n = wav_order(s, order);
        for (c = 0; c < n; c++)
            for (i = 0; i < 256; i++) out[i * nout + c] = s->pcm[order[c]][i];
        return;
    }
    {
        int L, R, C, Ls, Rs, S, M;
        float cm = g_gain_levels[s->center_mix_level];
        float sm = g_gain_levels[s->surround_mix_level];
        float wl[6] = {0}, wr[6] = {0};         /* weights indexed by decoding channel 1..5 */
        channel_roles(s->info.acmod, &L, &R, &C, &Ls, &Rs, &S, &M);

        if (downmix == 2) {
            /* Dolby Surround compatible Lt/Rt */
            float cmv = LEVEL_MINUS_3DB, smv = LEVEL_MINUS_3DB;
            if (M) { wl[M] = wr[M] = LEVEL_MINUS_3DB; }
            if (L) wl[L] = 1.0f;
            if (R) wr[R] = 1.0f;
            if (C) { wl[C] = cmv; wr[C] = cmv; }
            if (Ls) wl[Ls] = -smv;
            if (Rs) wr[Rs] = smv;
            if (Ls && Rs) { wl[Rs] = -smv; wr[Ls] = smv; }
            if (S) { wl[S] = -smv; wr[S] = smv; }
            {
                float nl = 0, nr = 0;
                for (c = 1; c <= 5; c++) { nl += fabsf(wl[c]); nr += fabsf(wr[c]); }
                nl = nl > 0 ? 1.0f / nl : 1.0f; nr = nr > 0 ? 1.0f / nr : 1.0f;
                for (c = 1; c <= 5; c++) { wl[c] *= nl; wr[c] *= nr; }
            }
            for (i = 0; i < 256; i++) {
                float l = 0, r = 0;
                for (c = 1; c <= s->fbw_channels; c++) { l += wl[c] * s->pcm[c][i]; r += wr[c] * s->pcm[c][i]; }
                out[i * nout + 0] = l;
                out[i * nout + 1] = r;
            }
        } else if (downmix == 1) {
            /* mono: Lo/Ro (normalised) then average at -3 dB */
            float nl, nr;
            if (M) { wl[M] = wr[M] = 1.0f; }
            if (L) wl[L] = 1.0f;
            if (R) wr[R] = 1.0f;
            if (C) { wl[C] = wr[C] = cm; }
            if (Ls) wl[Ls] = sm;
            if (Rs) wr[Rs] = sm;
            if (S) { wl[S] = wr[S] = sm * LEVEL_MINUS_3DB; }
            nl = nr = 0;
            for (c = 1; c <= 5; c++) { nl += wl[c]; nr += wr[c]; }
            nl = nl > 0 ? 1.0f / nl : 1.0f; nr = nr > 0 ? 1.0f / nr : 1.0f;
            for (c = 1; c <= 5; c++) { wl[c] *= nl * LEVEL_MINUS_3DB; wr[c] *= nr * LEVEL_MINUS_3DB; }
            for (i = 0; i < 256; i++) {
                float m = 0;
                for (c = 1; c <= s->fbw_channels; c++) m += (wl[c] + wr[c]) * s->pcm[c][i];
                out[i * nout] = m;
            }
        } else {
            /* 4 channels: L R Ls Rs, centre folded into the fronts */
            float fl = 1.0f / (1.0f + (C ? cm : 0.0f));
            for (i = 0; i < 256; i++) {
                float l = L ? s->pcm[L][i] : (M ? s->pcm[M][i] : 0);
                float r = R ? s->pcm[R][i] : (M ? s->pcm[M][i] : 0);
                float c = C ? s->pcm[C][i] * cm : 0;
                float ls = Ls ? s->pcm[Ls][i] : (S ? s->pcm[S][i] * LEVEL_MINUS_3DB : 0);
                float rs = Rs ? s->pcm[Rs][i] : (S ? s->pcm[S][i] * LEVEL_MINUS_3DB : 0);
                out[i * nout + 0] = (l + c) * fl;
                out[i * nout + 1] = (r + c) * fl;
                out[i * nout + 2] = ls;
                out[i * nout + 3] = rs;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */
eac3_dec_t *eac3_create(void)
{
    eac3_dec_t *s = (eac3_dec_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    tables_init();
    eac3_flush(s);
    return s;
}

void eac3_free(eac3_dec_t *dec) { free(dec); }

void eac3_flush(eac3_dec_t *s)
{
    memset(s->delay, 0, sizeof(s->delay));
    lfg_init(s);
}

void eac3_set_options(eac3_dec_t *s, int downmix, int drc)
{
    s->opt_downmix = downmix;
    s->opt_drc = drc;
}

static int decode_frame_impl(eac3_dec_t *s, const uint8_t *buf, int size, float *out, int *out_channels, int *num_blocks, int ext)
{
    br_t gb;
    int blk, nout, rc = 0, ret;
    eac3_info_t info;

    ret = eac3_parse_syncinfo(buf, size, &info);
    if (ret <= 0) { if (out_channels) *out_channels = 0; if (num_blocks) *num_blocks = 0; return -1; }
    nout = eac3_output_channels(&info, ext ? 0 : s->opt_downmix);
    if (out_channels) *out_channels = nout;
    if (num_blocks) *num_blocks = info.num_blocks;
    memset(out, 0, sizeof(float) * (size_t)info.num_blocks * 256 * nout);
    if (info.frame_size > size) return -1;
    if (ext ? (info.strmtyp != 0 && info.strmtyp != 1) : (info.strmtyp != 0 || info.substreamid != 0)) return -1;

    s->info = info;
    s->frame_size = info.frame_size;
    s->fbw_channels = info.channels - info.lfeon;
    s->channels = info.channels;
    s->lfe_ch = s->fbw_channels + 1;
    s->sr_code = info.sample_rate == 48000 ? 0 : (info.sample_rate == 44100 ? 1 : 2);
    s->center_mix_level = 5;            /* -4.5 dB default */
    s->surround_mix_level = 6;          /* -6 dB default   */
    if (info.lfeon) {
        s->start_freq[s->lfe_ch] = 0;
        s->end_freq[s->lfe_ch] = 7;
        s->num_exp_groups[s->lfe_ch] = 2;
        s->channel_in_cpl[s->lfe_ch] = 0;
    }

#ifdef EAC3_CONSISTENT_NOISE
    lfg_seed_from_data(s, buf, (unsigned)info.frame_size);
#endif
    br_init(&gb, buf, info.frame_size);
    if (parse_bsi(s, &gb) < 0 || parse_audfrm(s, &gb) < 0) return -1;

    for (blk = 0; blk < info.num_blocks; blk++) {
        if (rc == 0 && decode_audio_block(s, &gb, blk) < 0) rc = -1;
        if (rc != 0) {
            /* keep the time-domain state going with silence */
            int ch;
            for (ch = 1; ch <= s->channels; ch++) memset(s->pcm[ch], 0, sizeof(s->pcm[ch]));
        }
        emit_block(s, out + (size_t)blk * 256 * nout, nout);
    }
    return rc;
}

int eac3_decode_frame(eac3_dec_t *s, const uint8_t *buf, int size, float *out, int *out_channels, int *num_blocks)
{
    return decode_frame_impl(s, buf, size, out, out_channels, num_blocks, 0);
}

int eac3_decode_frame_ex(eac3_dec_t *s, const uint8_t *buf, int size, float *out, int *out_channels, int *num_blocks)
{
    int saved = s->opt_downmix, r;
    s->opt_downmix = 0;
    s->opt_coded_order = 1;
    r = decode_frame_impl(s, buf, size, out, out_channels, num_blocks, 1);
    s->opt_coded_order = 0;
    s->opt_downmix = saved;
    return r;
}
