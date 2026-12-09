/* emdf.c - EMDF container parsing, ETSI TS 102 366 annex H (see emdf.h). */
#include <string.h>
#include "emdf.h"
#include "joc_bits.h"

static int parse_mode(const uint8_t *buf, size_t nbytes, size_t bitpos, int mode, emdf_container_t *c)
{
    jbits_t b;
    unsigned len, id;
    size_t end;
    int plen, slen;
    static const int prim[4] = { -1, 8, 32, 128 }, sec[4] = { 0, 8, 32, 128 };

    memset(c, 0, sizeof(*c));
    jb_init(&b, buf, bitpos, nbytes * 8);
    if (jb_get(&b, 16) != EMDF_SYNC) return 0;
    len = jb_get(&b, 16);
    if (b.err || len == 0) return 0;
    end = b.pos + (size_t)len * 8;
    if (end > nbytes * 8) return 0;
    b.end = end;                                     /* nothing may be read past the declared container */
    c->start_bit = bitpos; c->end_bit = end; c->codecdata_mode = mode;

    c->version = (int)jb_get(&b, 2);
    if (c->version == 3) c->version += (int)jb_vbits(&b, 2);
    c->key_id = (int)jb_get(&b, 3);
    if (c->key_id == 7) c->key_id += (int)jb_vbits(&b, 3);
    if (c->version != 0) return 0;                   /* only version 0 is defined (H.2.2.2.2) */

    for (;;) {
        emdf_payload_t *p;
        int smploffste, aligned = 0;
        id = jb_get(&b, 5);
        if (b.err) return 0;
        if (id == 0) break;
        if (id == 0x1F) id += jb_vbits(&b, 5);
        if (c->npayloads >= EMDF_MAX_PAYLOADS) return 0;
        p = &c->p[c->npayloads];
        p->id = (int)id; p->smploffst = -1; p->duration = -1; p->groupid = -1;
        /* emdf_payload_config(), H.2.1.3 */
        smploffste = (int)jb_get(&b, 1);
        if (smploffste) { p->smploffst = (int)jb_get(&b, 11); jb_get(&b, 1); }
        if (jb_get(&b, 1)) p->duration = (int)jb_vbits(&b, 11);
        if (jb_get(&b, 1)) p->groupid = (int)jb_vbits(&b, 2);
        p->codecdatae = (int)jb_get(&b, 1);
        if (p->codecdatae) {
            if (mode == EMDF_CODECDATA_VARBITS) jb_vbits(&b, 8); else jb_get(&b, 8);
        }
        if (!jb_get(&b, 1)) {                        /* discard_unknown_payload == 0 */
            if (!smploffste) {
                aligned = (int)jb_get(&b, 1);
                if (aligned) jb_get(&b, 2);          /* create_duplicate, remove_duplicate */
            }
            if (smploffste || aligned) jb_get(&b, 7);/* priority, proc_allowed */
        }
        p->frame_aligned = aligned;
        p->size = jb_vbits(&b, 8);
        if (b.err || p->size == 0 || b.pos + p->size * 8 > end) return 0;
        p->bitpos = b.pos;
        b.pos += p->size * 8;
        c->npayloads++;
    }
    /* emdf_protection(), H.2.1.4 */
    plen = prim[jb_get(&b, 2)];
    slen = sec[jb_get(&b, 2)];
    if (b.err || plen < 0) return 0;
    jb_skip(&b, (size_t)plen + (size_t)slen);
    if (b.err) return 0;
    /* exact fit: at most 7 zero bits left to the byte boundary given by the container length */
    if (jb_left(&b) > 7 || !jb_zero_to_end(&b)) return 0;
    return 1;
}

int emdf_parse_at(const uint8_t *buf, size_t nbytes, size_t bitpos, int mode, emdf_container_t *c)
{
    if (mode != EMDF_CODECDATA_AUTO) return parse_mode(buf, nbytes, bitpos, mode, c);
    if (parse_mode(buf, nbytes, bitpos, EMDF_CODECDATA_SPEC, c)) return 1;
    return parse_mode(buf, nbytes, bitpos, EMDF_CODECDATA_VARBITS, c);
}

int emdf_find(const uint8_t *buf, size_t nbytes, int mode, emdf_container_t *c)
{
    size_t bit, nbits = nbytes * 8;
    if (nbytes < 6) return 0;
    for (bit = 0; bit + 48 <= nbits; bit++) {
        /* quick test of the 16-bit sync word before a full parse */
        unsigned w = 0; size_t k;
        for (k = 0; k < 16; k++) w = (w << 1) | ((buf[(bit + k) >> 3] >> (7 - ((bit + k) & 7))) & 1u);
        if (w != EMDF_SYNC) continue;
        if (emdf_parse_at(buf, nbytes, bit, mode, c) && c->npayloads > 0) return 1;
    }
    return 0;
}

const emdf_payload_t *emdf_payload(const emdf_container_t *c, int id)
{
    int i;
    for (i = 0; i < c->npayloads; i++)
        if (c->p[i].id == id) return &c->p[i];
    return NULL;
}
