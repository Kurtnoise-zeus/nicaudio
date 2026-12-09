/* emdf.h - EMDF container (ETSI TS 102 366 annex H) location and parsing in AC-3 / E-AC-3 syncframes.
 *
 * The container carries the Dolby Atmos payloads of ETSI TS 103 420: OAMD (payload id 11) and JOC (id 14).
 * Its position inside the syncframe is not signalled (auxdata or skip fields, H.1), so emdf_find() scans for
 * the 16-bit sync word 0x5838 at every bit position and keeps only a candidate that parses EXACTLY:
 * payload list closed by id 0, protection data present, end of data within 7 zero bits of the declared length.
 * A sync word in arbitrary audio data practically never passes that test. */
#ifndef NIC_EMDF_H
#define NIC_EMDF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EMDF_SYNC          0x5838
#define EMDF_MAX_PAYLOADS  32
#define EMDF_PAYLOAD_OAMD  11
#define EMDF_PAYLOAD_JOC   14

/* codecdatae == 1 is followed by 8 reserved bits (TS 102 366 H.2.1.3). An earlier reading (tests/eac3/atmos_info.py)
 * used variable_bits(8) there; the auto mode tries the spec first, then that variant, and reports which one fitted. */
enum { EMDF_CODECDATA_SPEC = 0, EMDF_CODECDATA_VARBITS = 1, EMDF_CODECDATA_AUTO = 2 };

typedef struct {
    int    id;
    int    smploffst;      /* sample offset, -1 when absent (payload applies from the first sample of the frame) */
    int    duration;       /* -1 when absent */
    int    groupid;        /* -1 when absent */
    int    codecdatae;
    int    frame_aligned;
    size_t bitpos;         /* first payload bit, absolute in the scanned buffer */
    size_t size;           /* payload size in bytes */
} emdf_payload_t;

typedef struct {
    size_t start_bit;      /* position of the sync word */
    size_t end_bit;        /* start_bit + 32 + 8 * emdf_container_length */
    int    version;
    int    key_id;
    int    codecdata_mode; /* EMDF_CODECDATA_SPEC or _VARBITS: the reading under which the container parsed */
    int    npayloads;
    emdf_payload_t p[EMDF_MAX_PAYLOADS];
} emdf_container_t;

/* Parses the container whose sync word starts at bit `bitpos`. mode: EMDF_CODECDATA_SPEC / _VARBITS / _AUTO.
 * Returns 1 when it parses exactly (see above), 0 otherwise. */
int emdf_parse_at(const uint8_t *buf, size_t nbytes, size_t bitpos, int mode, emdf_container_t *c);

/* Scans buf (a syncframe) for the first container that parses exactly and carries at least one payload.
 * Returns 1 and fills c, or 0. */
int emdf_find(const uint8_t *buf, size_t nbytes, int mode, emdf_container_t *c);

/* Payload with the given id in c, or NULL. */
const emdf_payload_t *emdf_payload(const emdf_container_t *c, int id);

#ifdef __cplusplus
}
#endif
#endif
