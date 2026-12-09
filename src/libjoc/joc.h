/* joc.h - Joint Object Coding side information, ETSI TS 103 420 clause 6.
 *
 * joc_parse()      : joc() payload -> header, per-object info and the raw Huffman-decoded values (6.2, 6.6.3)
 * joc_dequantize() : differential decoding (6.6.2) + dequantization (6.6.4) -> matrix [obj][dp][ch][pb]
 *
 * Interpolation (6.6.5) and reconstruction (6.6.6) work in the QMF domain and come with the QMF bank. */
#ifndef NIC_JOC_H
#define NIC_JOC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JOC_MAX_OBJECTS 16      /* joc_num_objects_bits <= 15 (6.3.2.4) */
#define JOC_MAX_CH      7
#define JOC_MAX_BANDS   23
#define JOC_MAX_DP      2
#define JOC_QMF_BANDS   64

/* return codes of joc_parse */
enum { JOC_ERR = 0, JOC_OK = 1, JOC_UNSUPPORTED = 2 };   /* UNSUPPORTED: reserved dmx/ext config -> keep the bed only */

typedef struct {
    int dmx_config;             /* joc_dmx_config_idx, table 47 */
    int num_channels;           /* 5 or 7, table 48 */
    int num_objects;
    int ext_config;
    int clipgain_x, clipgain_y;
    double clipgain;            /* 1 + y/32 * 2^(x-4), in [1; 8.75] (6.3.3.2) */
    int seq_count;              /* 0 = first frame or first frame after a splice */
    int present[JOC_MAX_OBJECTS];
    int num_bands[JOC_MAX_OBJECTS];
    int bands_idx[JOC_MAX_OBJECTS];
    int sparse[JOC_MAX_OBJECTS];
    int quant_idx[JOC_MAX_OBJECTS];   /* 0: 96 steps, 1: 192 steps */
    int slope[JOC_MAX_OBJECTS];       /* 0 smooth, 1 steep */
    int num_dpoints[JOC_MAX_OBJECTS];
    int offset_ts[JOC_MAX_OBJECTS][JOC_MAX_DP];
    /* Huffman-decoded values (unsigned symbols: differences modulo num_channels / nquant) */
    uint8_t chan_idx[JOC_MAX_OBJECTS][JOC_MAX_DP][JOC_MAX_BANDS];            /* sparse */
    uint8_t vec[JOC_MAX_OBJECTS][JOC_MAX_DP][JOC_MAX_BANDS];                 /* sparse */
    uint8_t mtx[JOC_MAX_OBJECTS][JOC_MAX_DP][JOC_MAX_CH][JOC_MAX_BANDS];     /* full */
    /* parse diagnostics */
    size_t bits_used;           /* bits consumed before the final padding */
    int exact;                  /* 1 when 0..7 zero padding bits closed the payload exactly */
} joc_frame_t;

int joc_parse(const uint8_t *buf, size_t bitpos, size_t size_bytes, joc_frame_t *j);

/* Readings of pseudocode 2 (sparse mode) that the text leaves open, see README "Atmos (JOC)". Default: 0 = literal. */
enum {
    JOC_OPT_SPARSE_CH_CUMULATIVE = 1,  /* carrier channel = running sum of the coded differences (literal: previous
                                          coded difference + current one) */
    JOC_OPT_SPARSE_FILL_CENTRE   = 2,  /* non-carrier channels = nquant/2 (dequantizes to 0); literal: offset 50/100 (0.40) */
    JOC_OPT_SPARSE_VEC_CARRY     = 4   /* the vector predictor follows the bands across carrier changes; literal:
                                          restarts from the new carrier's previous band value */
};

typedef float joc_matrix_t[JOC_MAX_OBJECTS][JOC_MAX_DP][JOC_MAX_CH][JOC_MAX_BANDS];

/* Fills dq for every present object (absent objects: all zero). */
void joc_dequantize(const joc_frame_t *j, int opts, joc_matrix_t dq);

/* Table 54: parameter band of QMF subband sb for joc_num_bands_idx 0..7 (1, 3, 5, 7, 9, 12, 15, 23 bands). */
int joc_sb_to_pb(int bands_idx, int sb);

#ifdef __cplusplus
}
#endif
#endif
