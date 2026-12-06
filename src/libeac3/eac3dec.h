/*
 * libeac3 - Enhanced AC-3 (E-AC-3, Dolby Digital Plus) decoder for NicAudio
 *
 * Decodes the independent substream 0 of an E-AC-3 stream (bsid 11..16) and,
 * through eac3_decode_frame_ex(), its dependent substreams (7.1 and other extended
 * layouts): up to 5.1 channels per frame, adaptive hybrid transform (AHT), spectral extension
 * (SPX), channel coupling, rematrixing, block switching, delta bit allocation,
 * dynamic range control.
 *
 * Not supported: enhanced coupling (ECPL, no known streams use it), reduced
 * sampling rates, transient pre-noise processing (ignored as in FFmpeg),
 * additional independent substreams, Dolby Atmos (JOC) object data (the 5.1/7.1
 * bed is decoded).
 *
 * The decoding process follows ETSI TS 102 366 (ATSC A/52 Annex E). Syntax
 * layout, tables and several algorithms were derived from the FFmpeg AC-3 /
 * E-AC-3 decoder (libavcodec/ac3dec.c, eac3dec.c) which is licensed under the
 * GNU LGPL v2.1 or later:
 *   Copyright (c) 2001 Fabrice Bellard
 *   Copyright (c) 2007-2008 Bartlomiej Wolowiec, Justin Ruggles
 * The inverse MDCT of liba52 (GPL, Michel Lespinasse / Aaron Holtzman) is used.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation; either version 2 of the License, or (at your option)
 * any later version.
 */
#ifndef EAC3DEC_H
#define EAC3DEC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EAC3_MAX_OUT_CHANNELS 6
#define EAC3_SAMPLES_PER_BLOCK 256

typedef struct eac3_info_s {
    int bsid;           /* bitstream id (11..16 for E-AC-3)                  */
    int strmtyp;        /* 0 independent, 1 dependent, 2 AC-3 convert        */
    int substreamid;
    int frame_size;     /* bytes                                              */
    int sample_rate;    /* Hz                                                 */
    int num_blocks;     /* audio blocks per frame (1, 2, 3 or 6)              */
    int acmod;
    int lfeon;
    int channels;       /* coded channels incl. LFE                           */
    int chanmap;        /* dependent substream custom channel map (16 bits, bit 15 = L), 0 if none */
} eac3_info_t;

/* Parse the sync information of a frame.
 * buf must hold at least 8 bytes.
 * Returns the frame size in bytes (>0) for a valid E-AC-3 frame,
 *         -1 for a valid plain AC-3 frame (bsid <= 10, use an AC-3 decoder),
 *          0 if there is no valid frame header at buf.
 * info may be NULL. */
int eac3_parse_syncinfo(const uint8_t *buf, int avail, eac3_info_t *info);

/* Number of output channels for a given stream and requested downmix
 * (0 = none, 1 = mono, 2 = Dolby Surround Lt/Rt, 4 = 2/2 quad). */
int eac3_output_channels(const eac3_info_t *info, int downmix);

typedef struct eac3_dec_s eac3_dec_t;

eac3_dec_t *eac3_create(void);
void        eac3_free(eac3_dec_t *dec);
/* Forget the overlap/delay state (call before decoding at a new position). */
void        eac3_flush(eac3_dec_t *dec);
/* downmix: 0, 1, 2 or 4 as above (applied only when it reduces the channel
 * count). drc: non-zero applies the stream's dynamic range control. */
void        eac3_set_options(eac3_dec_t *dec, int downmix, int drc);

/* Decode one independent frame (substream 0). Trailing dependent frames in the
 * buffer are ignored.
 * out must hold num_blocks*256*out_channels floats, interleaved, in WAV channel
 * order (L R C LFE Ls Rs). Returns 0 on success, <0 on error (out is then
 * silent). */
int eac3_decode_frame(eac3_dec_t *dec, const uint8_t *buf, int size, float *out,
                      int *out_channels, int *num_blocks);

/* Decode one frame of any kind handled by this decoder (independent substream with
 * any id, or dependent substream), without downmix. The coded channels are returned
 * in CODED order (Ch1..ChN as numbered by the stream's acmod, i.e. L C R Ls Rs for 3/2,
 * LFE last); *out_channels = info.channels. This is the order in which a dependent
 * substream's channels are assigned to the locations of its chanmap. Use one decoder
 * instance per substream (the overlap state is per instance).
 * Returns 0 on success, <0 on error. */
int eac3_decode_frame_ex(eac3_dec_t *dec, const uint8_t *buf, int size, float *out,
                         int *out_channels, int *num_blocks);

#ifdef __cplusplus
}
#endif

#endif /* EAC3DEC_H */
