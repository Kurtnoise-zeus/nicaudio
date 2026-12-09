/* oamd.c - Object Audio Metadata parsing, ETSI TS 103 420 clause 5 (see oamd.h). */
#include <string.h>
#include <math.h>
#include "oamd.h"
#include "joc_bits.h"

static const char *kLabelNames[RC_COUNT] = { "L", "R", "C", "LFE", "Ls", "Rs", "Lb", "Rb", "Tfl", "Tfr", "Tsl", "Tsr",
                                             "Tbl", "Tbr", "Lw", "Rw", "LFE2" };
const char *oamd_label_name(int rc) { return rc >= 0 && rc < RC_COUNT ? kLabelNames[rc] : "?"; }

/* Table 12: bed_channel_assignment[] index 9..0 -> labels */
static const int kStdBed[10][2] = {
    { RC_LFE2, -1 }, { RC_LW, RC_RW }, { RC_TBL, RC_TBR }, { RC_TSL, RC_TSR }, { RC_TFL, RC_TFR },
    { RC_LB, RC_RB }, { RC_LS, RC_RS }, { RC_LFE, -1 }, { RC_C, -1 }, { RC_L, RC_R } };
/* Table 13: nonstd_bed_channel_assignment[] index 16..0 */
static const int kNonStdBed[17] = { RC_LFE2, RC_RW, RC_LW, RC_TBR, RC_TBL, RC_TSR, RC_TSL, RC_TFR, RC_TFL,
                                    RC_RB, RC_LB, RC_RS, RC_LS, RC_LFE, RC_C, RC_R, RC_L };
static const int kIsfObjects[8] = { 4, 8, 10, 14, 15, 30, 0, 0 };                 /* table 11b */
static const int kSampleOffset[4] = { 8, 16, 18, 24 };                             /* table 23 */
static const int kRampIdx[16] = { 32, 64, 128, 256, 320, 480, 1000, 1001, 1024, 1600, 1601, 1602, 1920, 2000,
                                  2002, 2048 };                                    /* table 25 */
static const double kDistance[16] = { 1.1, 1.3, 1.6, 2.0, 2.5, 3.2, 4.0, 5.0, 6.3, 7.9, 10.0, 12.6, 15.8, 20.0,
                                      25.1, 50.1 };                                /* table 15 */
static const double kDepth[4] = { 0.25, 0.5, 1.0, 2.0 };                           /* table 16 */

/* Element `index` of an n-element flag array read as the n-bit value v (first bit read = MSB of v). */
static int flag(unsigned v, int n, int index, int opts)
{
    int bit = (opts & OAMD_OPT_ARRAY_MSB0) ? n - 1 - index : index;
    return (int)((v >> bit) & 1u);
}

static int sext(unsigned v, int n) { return (v & (1u << (n - 1))) ? (int)v - (1 << n) : (int)v; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void default_basic(oamd_object_t *o) { o->priority = 0; o->gain_db = -1000; }
static void default_render(oamd_object_t *o)
{
    o->x = o->y = 0.5; o->z = 0; o->xb = 31; o->yb = 31; o->zb = 0;
    o->width = o->depth = o->height = 0; o->zone = 0; o->enable_elevation = 1; o->screen_ref = 0;
    o->screen_factor = 0; o->depth_factor = 1; o->snap = 0; o->distance_specified = 0; o->distance_factor = 0;
}

void oamd_reset(oamd_t *o)
{
    int i;
    memset(o, 0, sizeof(*o));
    for (i = 0; i < OAMD_MAX_OBJECTS; i++) { default_basic(&o->cur[i]); default_render(&o->cur[i]); o->cur[i].gain_db = 0; }
}

static int program_assignment(jbits_t *b, int opts, oamd_t *o)
{
    int beds, k;
    o->dyn_only = (int)jb_get(b, 1);
    o->num_bed_objects = 0; o->num_isf_objects = 0; o->num_dynamic = 0; o->num_bed_instances = 0;
    if (o->dyn_only) {
        o->lfe_present = (int)jb_get(b, 1);
        o->has_dynamic = 1;
        if (o->lfe_present) { o->bed_labels[0] = RC_LFE; o->num_bed_objects = 1; o->num_bed_instances = 1; }
        o->num_dynamic = o->object_count - o->num_bed_objects;   /* not signalled in this case */
        return !b->err;
    }
    o->content = (int)jb_get(b, 4);
    o->has_beds = flag(o->content, 4, 3, opts);
    o->has_isf = flag(o->content, 4, 2, opts);
    o->has_dynamic = flag(o->content, 4, 1, opts);
    if (o->has_beds) {
        o->bed_distribute = (int)jb_get(b, 1);
        o->num_bed_instances = jb_get(b, 1) ? (int)jb_get(b, 3) + 2 : 1;
        for (beds = 0; beds < o->num_bed_instances; beds++) {
            if (jb_get(b, 1)) {                                   /* b_lfe_only */
                if (o->num_bed_objects < OAMD_MAX_BEDS * RC_COUNT) o->bed_labels[o->num_bed_objects++] = RC_LFE;
            } else if (jb_get(b, 1)) {                            /* b_standard_chan_assign */
                unsigned v = jb_get(b, 10);
                for (k = 9; k >= 0; k--)                          /* list order: index 9 first? see note below */
                    if (flag(v, 10, k, opts)) {
                        int l;
                        for (l = 0; l < 2; l++)
                            if (kStdBed[k][l] >= 0 && o->num_bed_objects < OAMD_MAX_BEDS * RC_COUNT)
                                o->bed_labels[o->num_bed_objects++] = kStdBed[k][l];
                    }
            } else {
                unsigned v = jb_get(b, 17);
                for (k = 16; k >= 0; k--)
                    if (flag(v, 17, k, opts) && o->num_bed_objects < OAMD_MAX_BEDS * RC_COUNT)
                        o->bed_labels[o->num_bed_objects++] = kNonStdBed[k];
            }
        }
    }
    if (o->has_isf) {
        o->isf_idx = (int)jb_get(b, 3);
        o->num_isf_objects = kIsfObjects[o->isf_idx];
    }
    if (o->has_dynamic) {
        int n = (int)jb_get(b, 5);
        if (n == 0x1F) n += (int)jb_get(b, 7);
        o->num_dynamic = n + 1;
    }
    if (flag(o->content, 4, 0, opts)) {                          /* reserved data, size includes its padding */
        int size = (int)jb_get(b, 4) + 1;
        jb_skip(b, (size_t)size * 8);
    }
    return !b->err;
}
/* Note on the bed list order: 5.6.1.1.4 orders the labels "like the array elements, starting with bit 0"; with the
 * table indices running 9..0 (L/R first) the natural speaker order L R C LFE Ls Rs ... is index 9 first, which is
 * what the loops above produce. Only the order of the bed objects depends on it, not the parse. */

static void object_basic_info(jbits_t *b, int status, int opts, oamd_object_t *o, double prev_gain)
{
    unsigned arr = status == 1 ? 3u : jb_get(b, 2);
    if (flag(arr, 2, 1, opts)) {                                  /* object_gain_idx, table 18 */
        int g = (int)jb_get(b, 2);
        if (g == 0) o->gain_db = 0;
        else if (g == 1) o->gain_db = -1000;
        else if (g == 2) { int v = (int)jb_get(b, 6); o->gain_db = v < 15 ? 15 - v : 14 - v; }
        else o->gain_db = prev_gain;
    }
    if (flag(arr, 2, 0, opts)) {
        if (jb_get(b, 1)) o->priority = 1.0;                      /* b_default_object_priority */
        else o->priority = jb_get(b, 5) / 32.0;
    }
}

static void object_render_info(jbits_t *b, int blk, int status, int opts, oamd_object_t *o)
{
    unsigned arr = status == 1 ? 15u : jb_get(b, 4);
    int t31 = (opts & OAMD_OPT_RENDER_TABLE31) != 0;
    int i_pos = t31 ? 3 : 0, i_zone = t31 ? 2 : 1, i_size = t31 ? 1 : 2, i_scr = t31 ? 0 : 3;
    if (flag(arr, 4, i_pos, opts)) {
        int diff = blk != 0 ? (int)jb_get(b, 1) : 0;
        if (diff) {
            o->xb = clampi(o->xb + sext(jb_get(b, 3), 3), 0, 62);
            o->yb = clampi(o->yb + sext(jb_get(b, 3), 3), 0, 62);
            o->zb = clampi(o->zb + sext(jb_get(b, 3), 3), -15, 15);
        } else {
            int zs;
            o->xb = (int)jb_get(b, 6);
            o->yb = (int)jb_get(b, 6);
            zs = (int)jb_get(b, 1);
            o->zb = (zs ? 1 : -1) * (int)jb_get(b, 4);
        }
        o->x = o->xb / 62.0 > 1.0 ? 1.0 : o->xb / 62.0;
        o->y = o->yb / 62.0 > 1.0 ? 1.0 : o->yb / 62.0;
        o->z = o->zb / 15.0;
        o->distance_specified = (int)jb_get(b, 1);
        if (o->distance_specified) o->distance_factor = jb_get(b, 1) ? 1e9 : kDistance[jb_get(b, 4)];
    }
    if (flag(arr, 4, i_zone, opts)) {
        o->zone = (int)jb_get(b, 3);
        o->enable_elevation = (int)jb_get(b, 1);
    }
    if (flag(arr, 4, i_size, opts)) {
        int s = (int)jb_get(b, 2);
        if (s == 0) o->width = o->depth = o->height = 0;
        else if (s == 1) o->width = o->depth = o->height = jb_get(b, 5) / 31.0;
        else if (s == 2) { o->width = jb_get(b, 5) / 31.0; o->depth = jb_get(b, 5) / 31.0; o->height = jb_get(b, 5) / 31.0; }
        else b->err = 1;                                          /* reserved */
    }
    if (flag(arr, 4, i_scr, opts)) {
        o->screen_ref = (int)jb_get(b, 1);
        if (o->screen_ref) { o->screen_factor = (jb_get(b, 3) + 1) / 8.0; o->depth_factor = kDepth[jb_get(b, 2)]; }
        else o->screen_factor = 0;
    }
    o->snap = (int)jb_get(b, 1);
}

static int object_element(jbits_t *b, int opts, oamd_t *o)
{
    int blk, j, code;
    /* md_update_info(), 5.5.6 */
    code = (int)jb_get(b, 2);
    if (code == 1) o->sample_offset = kSampleOffset[jb_get(b, 2)];
    else if (code == 2) o->sample_offset = (int)jb_get(b, 5);
    else if (code == 3) return 0;                                 /* reserved */
    else o->sample_offset = 0;
    o->num_blocks = (int)jb_get(b, 3) + 1;
    for (blk = 0; blk < o->num_blocks; blk++) {                   /* block_update_info(), 5.5.7 */
        int rc;
        o->block_offset[blk] = (int)jb_get(b, 6);
        rc = (int)jb_get(b, 2);
        if (rc == 0) o->ramp[blk] = 0;
        else if (rc == 1) o->ramp[blk] = 512;
        else if (rc == 2) o->ramp[blk] = 1536;
        else o->ramp[blk] = jb_get(b, 1) ? kRampIdx[jb_get(b, 4)] : (int)jb_get(b, 11);
    }
    if (!jb_get(b, 1)) jb_get(b, 5);                              /* b_reserved_data_not_present */
    /* object_data(), 5.5.8: object-major, then blocks */
    for (j = 0; j < o->object_count && j < OAMD_MAX_OBJECTS; j++) {
        int bed_or_isf = j < o->num_bed_objects + o->num_isf_objects;
        oamd_object_t st = o->cur[j];
        for (blk = 0; blk < o->num_blocks; blk++) {
            int not_active = (int)jb_get(b, 1), bs, rs;
            double prev_gain = j > 0 ? o->blk[blk][j - 1].gain_db : 0.0;
            /* object_info_block(), 5.5.9 */
            bs = not_active ? 0 : (blk == 0 ? 1 : (int)jb_get(b, 2));
            st.active = !not_active;
            if (bs == 0) default_basic(&st);
            else if (bs == 1 || bs == 3) object_basic_info(b, bs, opts, &st, prev_gain);
            rs = not_active ? 0 : (!bed_or_isf ? (blk == 0 ? 1 : (int)jb_get(b, 2)) : 0);
            if (rs == 0) default_render(&st);
            else if (rs == 1 || rs == 3) object_render_info(b, blk, rs, opts, &st);
            if (jb_get(b, 1)) {                                   /* additional table data */
                int size = (int)jb_get(b, 4) + 1;
                jb_skip(b, (size_t)size * 8);
            }
            o->blk[blk][j] = st;
            if (b->err) return 0;
        }
        o->cur[j] = st;
    }
    o->have_cur = 1;
    return !b->err;
}

int oamd_parse(const uint8_t *buf, size_t bitpos, size_t size_bytes, int opts, oamd_t *o)
{
    jbits_t b;
    int i, n, ok_elements = 1, found = 0;

    jb_init(&b, buf, bitpos, bitpos + size_bytes * 8);
    o->object_element_found = 0; o->counts_consistent = 0; o->elements_exact = 0; o->payload_exact = 0;
    o->version = (int)jb_get(&b, 2);
    if (o->version == 3) o->version += (int)jb_get(&b, 3);
    if (o->version != 0) return 0;                                /* only version 0 is specified */
    n = (int)jb_get(&b, 5);
    if (n == 0x1F) n += (int)jb_get(&b, 7);
    o->object_count = n + 1;
    if (!program_assignment(&b, opts, o)) return 0;
    o->counts_consistent = o->num_bed_objects + o->num_isf_objects + o->num_dynamic == o->object_count;
    o->alt_present = (int)jb_get(&b, 1);
    n = (int)jb_get(&b, 4);
    if (n == 0xF) n += (int)jb_get(&b, 5);
    o->num_elements = n;
    for (i = 0; i < o->num_elements; i++) {
        /* oa_element_md(), 5.5.4 */
        int id = (int)jb_get(&b, 4), alt = 0;
        size_t size = (size_t)jb_vbits_max(&b, 4, 4) + 1, end = b.pos + size * 8;
        if (b.err || end > b.end) return 0;
        if (o->alt_present) alt = (int)jb_get(&b, 4);
        jb_get(&b, 1);                                            /* b_discard_unknown_element */
        if (id == 1 && alt == 0 && !found) {                      /* object_element, default alternative */
            jbits_t e = b;
            e.end = end;
            if (!object_element(&e, opts, o)) ok_elements = 0;
            else if (!jb_zero_to_end(&e)) ok_elements = 0;
            found = 1;
        }
        b.pos = end;                                              /* trim / extended / reserved: skipped by size */
    }
    o->object_element_found = found;
    o->elements_exact = found && ok_elements;
    o->payload_exact = !b.err && jb_left(&b) <= 7 && jb_zero_to_end(&b);
    return !b.err;
}
