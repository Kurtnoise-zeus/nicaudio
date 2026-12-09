/* joc.c - JOC side information parsing and dequantization, ETSI TS 103 420 clause 6 (see joc.h). */
#include <string.h>
#include <math.h>
#include "joc.h"
#include "joc_tables.h"
#include "joc_bits.h"

static const int kNumBands[8] = { 1, 3, 5, 7, 9, 12, 15, 23 };     /* table 50 */
static const int kNumChannels[8] = { 5, 7, 7, 5, 7, 0, 0, 0 };     /* table 48, 5..7 reserved */

/* Table 54, one row per group of QMF subbands; columns in the order of the table: 23 15 12 9 7 5 3 1 bands.
 * The table is printed in the standard only (not in the ETSI zip); entered by hand, checked by tests/joc. */
static const struct { int first, last; unsigned char pb[8]; } kTable54[] = {
    {  0,  0, {  0,  0,  0, 0, 0, 0, 0, 0 } }, {  1,  1, {  1,  1,  1, 1, 1, 1, 0, 0 } },
    {  2,  2, {  2,  2,  2, 2, 2, 1, 0, 0 } }, {  3,  3, {  3,  3,  3, 3, 2, 2, 1, 0 } },
    {  4,  4, {  4,  4,  4, 3, 3, 2, 1, 0 } }, {  5,  5, {  5,  5,  4, 4, 3, 2, 1, 0 } },
    {  6,  6, {  6,  6,  5, 4, 3, 2, 1, 0 } }, {  7,  7, {  7,  7,  5, 5, 3, 2, 1, 0 } },
    {  8,  8, {  8,  8,  6, 5, 4, 2, 1, 0 } }, {  9,  9, {  9,  9,  6, 6, 4, 3, 1, 0 } },
    { 10, 10, { 10,  9,  6, 6, 4, 3, 1, 0 } }, { 11, 11, { 11, 10,  7, 6, 4, 3, 1, 0 } },
    { 12, 13, { 12, 10,  7, 6, 4, 3, 1, 0 } }, { 14, 15, { 13, 11,  8, 7, 5, 3, 2, 0 } },
    { 16, 17, { 14, 11,  8, 7, 5, 3, 2, 0 } }, { 18, 19, { 15, 12,  9, 7, 5, 3, 2, 0 } },
    { 20, 22, { 16, 12,  9, 7, 5, 3, 2, 0 } }, { 23, 25, { 17, 13, 10, 8, 6, 4, 2, 0 } },
    { 26, 29, { 18, 13, 10, 8, 6, 4, 2, 0 } }, { 30, 34, { 19, 13, 10, 8, 6, 4, 2, 0 } },
    { 35, 40, { 20, 14, 11, 8, 6, 4, 2, 0 } }, { 41, 47, { 21, 14, 11, 8, 6, 4, 2, 0 } },
    { 48, 63, { 22, 14, 11, 8, 6, 4, 2, 0 } },
};

int joc_sb_to_pb(int bands_idx, int sb)
{
    size_t r;
    if (bands_idx < 0 || bands_idx > 7 || sb < 0 || sb >= JOC_QMF_BANDS) return 0;
    for (r = 0; r < sizeof(kTable54) / sizeof(kTable54[0]); r++)
        if (sb >= kTable54[r].first && sb <= kTable54[r].last) return kTable54[r].pb[7 - bands_idx];
    return 0;
}

/* Pseudocode 4. The trees are complete prefix codes; the step limit only protects against a corrupted table. */
static int huff_decode(const int (*tab)[2], jbits_t *b)
{
    int node = 0, steps = 0;
    do {
        node = tab[node][jb_get(b, 1)];
        if (++steps > 32 || b->err) { b->err = 1; return 0; }
    } while (node > 0);
    return -node - 1;
}

int joc_parse(const uint8_t *buf, size_t bitpos, size_t size_bytes, joc_frame_t *j)
{
    jbits_t b;
    int obj, dp, ch, pb;

    memset(j, 0, sizeof(*j));
    jb_init(&b, buf, bitpos, bitpos + size_bytes * 8);

    /* joc_header(), 6.2.2 */
    j->dmx_config = (int)jb_get(&b, 3);
    j->num_objects = (int)jb_get(&b, 6) + 1;
    j->ext_config = (int)jb_get(&b, 3);
    if (b.err) return JOC_ERR;
    j->num_channels = kNumChannels[j->dmx_config];
    if (j->num_channels == 0 || j->ext_config != 0) return JOC_UNSUPPORTED;   /* reserved values */
    if (j->num_objects > JOC_MAX_OBJECTS) return JOC_ERR;                      /* bits > 15 is not allowed */

    /* joc_info(), 6.2.3 */
    j->clipgain_x = (int)jb_get(&b, 3);
    j->clipgain_y = (int)jb_get(&b, 5);
    j->clipgain = 1.0 + j->clipgain_y / 32.0 * ldexp(1.0, j->clipgain_x - 4);
    j->seq_count = (int)jb_get(&b, 10);
    for (obj = 0; obj < j->num_objects; obj++) {
        j->present[obj] = (int)jb_get(&b, 1);
        if (!j->present[obj]) continue;
        j->bands_idx[obj] = (int)jb_get(&b, 3);
        j->num_bands[obj] = kNumBands[j->bands_idx[obj]];
        j->sparse[obj] = (int)jb_get(&b, 1);
        j->quant_idx[obj] = (int)jb_get(&b, 1);
        /* joc_data_point_info(), 6.2.4 */
        j->slope[obj] = (int)jb_get(&b, 1);
        j->num_dpoints[obj] = (int)jb_get(&b, 1) + 1;
        if (j->slope[obj])
            for (dp = 0; dp < j->num_dpoints[obj]; dp++) j->offset_ts[obj][dp] = (int)jb_get(&b, 5) + 1;
    }
    if (b.err) return JOC_ERR;

    /* joc_data(), 6.2.5 */
    for (obj = 0; obj < j->num_objects; obj++) {
        int nb = j->num_bands[obj], fine = j->quant_idx[obj];
        if (!j->present[obj]) continue;
        for (dp = 0; dp < j->num_dpoints[obj]; dp++) {
            if (j->sparse[obj]) {
                const int (*idx)[2] = j->num_channels == 5 ? joc_huff_code_5ch_pos_index_sparse
                                                           : joc_huff_code_7ch_pos_index_sparse;
                const int (*vec)[2] = fine ? joc_huff_code_fine_coeff_sparse : joc_huff_code_coarse_coeff_sparse;
                j->chan_idx[obj][dp][0] = (uint8_t)jb_get(&b, 3);
                if (j->chan_idx[obj][dp][0] >= j->num_channels) return JOC_ERR;
                for (pb = 1; pb < nb; pb++) j->chan_idx[obj][dp][pb] = (uint8_t)huff_decode(idx, &b);
                for (pb = 0; pb < nb; pb++) j->vec[obj][dp][pb] = (uint8_t)huff_decode(vec, &b);
            } else {
                const int (*mtx)[2] = fine ? joc_huff_code_fine_generic : joc_huff_code_coarse_generic;
                for (ch = 0; ch < j->num_channels; ch++)
                    for (pb = 0; pb < nb; pb++) j->mtx[obj][dp][ch][pb] = (uint8_t)huff_decode(mtx, &b);
            }
            if (b.err) return JOC_ERR;
        }
    }
    /* joc_ext_data() only when ext_config > 0 (rejected above); then 0..7 padding bits */
    j->bits_used = b.pos - bitpos;
    j->exact = jb_left(&b) <= 7 && jb_zero_to_end(&b);
    return JOC_OK;
}

void joc_dequantize(const joc_frame_t *j, int opts, joc_matrix_t dq)
{
    int obj, dp, ch, pb;
    memset(dq, 0, sizeof(joc_matrix_t));
    for (obj = 0; obj < j->num_objects; obj++) {
        int nq, nb = j->num_bands[obj], nch = j->num_channels;
        double step;
        int q[JOC_MAX_CH][JOC_MAX_BANDS];
        if (!j->present[obj]) continue;
        nq = j->quant_idx[obj] ? 192 : 96;
        step = 820.0 / (4096.0 * (1 + j->quant_idx[obj]));           /* pseudocode 5 */
        for (dp = 0; dp < j->num_dpoints[obj]; dp++) {
            if (j->sparse[obj]) {                                      /* pseudocode 2 */
                int offset = j->quant_idx[obj] ? 100 : 50;
                int fill = (opts & JOC_OPT_SPARSE_FILL_CENTRE) ? nq / 2 : offset;
                int carrier = 0, value = 0;
                for (pb = 0; pb < nb; pb++) {
                    int code = j->chan_idx[obj][dp][pb];
                    if (pb == 0) carrier = code;
                    else if (opts & JOC_OPT_SPARSE_CH_CUMULATIVE) carrier = (carrier + code) % nch;
                    else carrier = (j->chan_idx[obj][dp][pb - 1] + code) % nch;
                    if (pb == 0) value = (offset + j->vec[obj][dp][pb]) % nq;
                    else if (opts & JOC_OPT_SPARSE_VEC_CARRY) value = (value + j->vec[obj][dp][pb]) % nq;
                    else value = (q[carrier][pb - 1] + j->vec[obj][dp][pb]) % nq;
                    for (ch = 0; ch < nch; ch++) q[ch][pb] = ch == carrier ? value : fill;
                }
            } else {                                                   /* pseudocode 3 ([pb] read as [0] at pb 0) */
                for (ch = 0; ch < nch; ch++) {
                    q[ch][0] = (nq / 2 + j->mtx[obj][dp][ch][0]) % nq;
                    for (pb = 1; pb < nb; pb++) q[ch][pb] = (q[ch][pb - 1] + j->mtx[obj][dp][ch][pb]) % nq;
                }
            }
            for (ch = 0; ch < nch; ch++)
                for (pb = 0; pb < nb; pb++) dq[obj][dp][ch][pb] = (float)((q[ch][pb] - nq / 2) * step);
        }
    }
}
