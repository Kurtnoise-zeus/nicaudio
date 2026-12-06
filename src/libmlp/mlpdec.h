/*-----------------------------------------------------------------------------
    mlpdec.h - MLP (Meridian Lossless Packing) and Dolby TrueHD lossless decoder

    Decodes one access unit at a time. The result is bit exact (lossless): samples are returned as signed
    integers scaled to 24 bits (full scale = 2^23), channels in the "native" order of the stream layout
    (L R C LFE Lb Rb Lc Rc Cb Ls Rs Ct Ltf Ctf Rtf Ltb Ctb Rtb ... i.e. ascending channel id, the order of
    WAV / FFmpeg), see mlp_info_t.mask.

    The bitstream syntax follows the published description of MLP / TrueHD (restart headers, matrices,
    FIR / IIR prediction filters, Huffman coded residuals) and the behaviour of FFmpeg's reference decoder
    (libavcodec/mlpdec.c, LGPL 2.1+), against which it is verified bit for bit.
-----------------------------------------------------------------------------*/
#ifndef NIC_MLPDEC_H
#define NIC_MLPDEC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MLP_MAX_BLOCKSIZE 160            /* samples per access unit (40 * 4 for 192 kHz) */
#define MLP_MAX_OUT_CHANNELS 8

/* channel ids (same numbering as FFmpeg's AVChannel); mask bit n = channel n present */
enum {
    MLPCH_FL = 0, MLPCH_FR, MLPCH_FC, MLPCH_LFE, MLPCH_BL, MLPCH_BR, MLPCH_FLC, MLPCH_FRC, MLPCH_BC, MLPCH_SL, MLPCH_SR,
    MLPCH_TC, MLPCH_TFL, MLPCH_TFC, MLPCH_TFR, MLPCH_TBL, MLPCH_TBC, MLPCH_TBR,
    MLPCH_WL = 31, MLPCH_WR, MLPCH_SDL, MLPCH_SDR, MLPCH_LFE2
};

typedef struct mlp_info_s {
    int      is_truehd;          /* 1 TrueHD, 0 MLP */
    int      sample_rate;
    int      bits;               /* 16 / 20 / 24 (TrueHD: 24) */
    int      access_unit_size;   /* samples per access unit */
    int      num_substreams;
    int      substream_info;
    int      atmos;              /* a 4th substream with the spatial flag is present (not decoded) */
    int      channels;           /* output channels of the decoded presentation (0 until a restart header is seen) */
    uint64_t mask;               /* channel mask of the decoded presentation */
} mlp_info_t;

typedef struct mlp_dec_s mlp_dec_t;

mlp_dec_t *mlp_create(void);
void       mlp_destroy(mlp_dec_t *);

/* downmix: 0 = richest presentation (default), 2 = stereo, 6 = 5.1 (the smallest substream whose layout contains it). */
void       mlp_set_presentation(mlp_dec_t *, int downmix);

/* Forget the stream state (to be called before decoding from a random access point, which must be an access unit
 * that carries a major sync). */
void       mlp_flush(mlp_dec_t *);

/* Parses the major sync of an access unit without decoding (returns 0 and fills info, -1 if there is none / invalid). */
int        mlp_parse_major_sync(const uint8_t *buf, int size, mlp_info_t *info);

/* Decodes one access unit (buf = whole unit incl. its 4 byte header, size = its length).
 * out receives nsamples * channels int32 values (24 bit scale), interleaved.
 * Returns the number of samples (>= 0, 0 when the unit carries no audio yet, e.g. before the first major sync),
 * or -1 on a corrupt unit. */
int        mlp_decode_au(mlp_dec_t *, const uint8_t *buf, int size, int32_t *out, int out_capacity_samples);

const mlp_info_t *mlp_get_info(const mlp_dec_t *);

#ifdef __cplusplus
}
#endif
#endif
