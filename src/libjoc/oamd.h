/* oamd.h - Object Audio Metadata, ETSI TS 103 420 clause 5 (payload id 11 of the EMDF container).
 *
 * oamd_parse() decodes object_audio_metadata_payload(): program assignment (beds, ISF, dynamic objects), the
 * timing of up to 8 property updates per frame (md_update_info) and, per object and update, gain, priority,
 * position, distance, size, zone constraints, screen anchoring and snap (object_element). trim_element and
 * extended_object_element are skipped through their size field.
 *
 * Property "reuse" and differential positions refer to the previous update, so one oamd_t must be kept per stream
 * and passed to every frame in order (oamd_reset() at a seek or a splice). */
#ifndef NIC_OAMD_H
#define NIC_OAMD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OAMD_MAX_OBJECTS 160    /* object_count_bits: 5 bits + 7-bit extension -> 159 */
#define OAMD_MAX_BLOCKS  8      /* num_obj_info_blocks */
#define OAMD_MAX_BEDS    9      /* num_bed_instances_bits + 2, 3 bits */

/* Speaker labels, in the order of table 13 index 16..0 */
enum { RC_L, RC_R, RC_C, RC_LFE, RC_LS, RC_RS, RC_LB, RC_RB, RC_TFL, RC_TFR, RC_TSL, RC_TSR, RC_TBL, RC_TBR,
       RC_LW, RC_RW, RC_LFE2, RC_COUNT };

/* The standard numbers the elements of the flag arrays (content_description[], bed_channel_assignment[],
 * obj_basic_info[], obj_render_info[] ...) but does not say how an index maps to the bits as read, and the syntax
 * of object_render_info() (index 0 = position) disagrees with table 31 (index 3 = position).
 * The parser takes both decisions as options; tests/joc/oamd_calibrate picks them from real streams. */
enum {
    OAMD_OPT_ARRAY_MSB0    = 1,  /* array[0] = first bit read (else: array[i] = bit of weight 2^i of the field) */
    OAMD_OPT_RENDER_TABLE31 = 2  /* obj_render_info[] indices as in table 31 (else: as in the syntax of 5.5.11) */
};

typedef struct {
    int    active;              /* !b_object_not_active */
    double gain_db;             /* -1000 = -inf */
    double priority;
    double x, y, z;             /* room/screen coordinates: x,y in [0;1], z in [-1;1] */
    int    xb, yb, zb;          /* standard precision codes (z signed), base of differential coding */
    int    distance_specified;
    double distance_factor;     /* table 15, 1e9 = infinity */
    double width, depth, height;
    int    zone;                /* zone_constraints_idx */
    int    enable_elevation;
    int    screen_ref;
    double screen_factor, depth_factor;
    int    snap;
} oamd_object_t;

typedef struct {
    /* header and program assignment */
    int version;
    int object_count;
    int dyn_only, lfe_present;
    int content;                /* content_description[] as read (4 bits, first bit = MSB) */
    int has_beds, has_isf, has_dynamic;
    int bed_distribute;
    int num_bed_instances;
    int bed_labels[OAMD_MAX_BEDS * RC_COUNT];   /* speaker label of each bed object, in object order */
    int num_bed_objects;
    int isf_idx, num_isf_objects;
    int num_dynamic;
    int alt_present, num_elements;
    /* timing of this frame (md_update_info) */
    int sample_offset;
    int num_blocks;
    int block_offset[OAMD_MAX_BLOCKS];          /* start_sample = sample_offset + 32 * block_offset (5.3.2) */
    int ramp[OAMD_MAX_BLOCKS];                  /* ramp_duration in samples */
    /* object properties after each update of this frame; cur = state carried to the next frame */
    oamd_object_t blk[OAMD_MAX_BLOCKS][OAMD_MAX_OBJECTS];
    oamd_object_t cur[OAMD_MAX_OBJECTS];
    int have_cur;
    /* diagnostics for the calibration of the open readings */
    int object_element_found;
    int counts_consistent;      /* beds + ISF + dynamic == object_count */
    int elements_exact;         /* every object_element ended inside its size with zero padding */
    int payload_exact;          /* the payload ended with zero padding only */
} oamd_t;

void oamd_reset(oamd_t *o);
/* Returns 1 when the payload parsed (an unsupported version returns 0 and leaves o->cur unchanged). */
int  oamd_parse(const uint8_t *buf, size_t bitpos, size_t size_bytes, int opts, oamd_t *o);
const char *oamd_label_name(int rc);

#ifdef __cplusplus
}
#endif
#endif
