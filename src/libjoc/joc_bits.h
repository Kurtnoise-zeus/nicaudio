/* joc_bits.h - MSB-first bit reader shared by the EMDF / JOC / OAMD parsers (libjoc).
 *
 * Positions are absolute bit offsets into the buffer. Reading past `end` never touches memory outside the
 * buffer: it sets `err` and returns 0, so a truncated or corrupted payload can only produce an error flag. */
#ifndef NIC_JOC_BITS_H
#define NIC_JOC_BITS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *d;
    size_t pos;   /* next bit to read            */
    size_t end;   /* first bit that may not be read */
    int err;      /* set when a read went past end  */
} jbits_t;

static inline void jb_init(jbits_t *b, const uint8_t *d, size_t bitpos, size_t bitend)
{
    b->d = d; b->pos = bitpos; b->end = bitend; b->err = 0;
}

static inline unsigned jb_get(jbits_t *b, int n)   /* n <= 32 */
{
    unsigned v = 0;
    if (n <= 0) return 0;
    if (b->pos + (size_t)n > b->end) { b->err = 1; b->pos = b->end; return 0; }
    while (n--) {
        v = (v << 1) | ((b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1u);
        b->pos++;
    }
    return v;
}

static inline void jb_skip(jbits_t *b, size_t n)
{
    if (b->pos + n > b->end) { b->err = 1; b->pos = b->end; } else b->pos += n;
}

static inline size_t jb_left(const jbits_t *b) { return b->end > b->pos ? b->end - b->pos : 0; }

/* variable_bits(n), ETSI TS 102 366 H.2.1.2.1 */
static inline unsigned jb_vbits(jbits_t *b, int n)
{
    unsigned v = 0;
    int guard = 0;
    for (;;) {
        v += jb_get(b, n);
        if (!jb_get(b, 1) || b->err) return v;
        if (++guard > 8) { b->err = 1; return v; }   /* no legal field needs more groups */
        v = (v << n) + (1u << n);
    }
}

/* variable_bits_max(n, max_num_groups), ETSI TS 103 420 5.5.1 (transcribed literally) */
static inline unsigned jb_vbits_max(jbits_t *b, int n, int max_groups)
{
    unsigned v = jb_get(b, n);
    int groups = 1, more = (int)jb_get(b, 1);
    if (max_groups > groups) {
        if (more) { v <<= n; v += 1u << n; }
        while (more && !b->err) {
            v += jb_get(b, n);
            more = (int)jb_get(b, 1);
            if (groups >= max_groups) break;
            if (more) { v <<= n; v += 1u << n; groups++; }
        }
    }
    return v;
}

/* True when the bits from pos to end are all zero (padding check). */
static inline int jb_zero_to_end(const jbits_t *b)
{
    size_t p;
    for (p = b->pos; p < b->end; p++)
        if ((b->d[p >> 3] >> (7 - (p & 7))) & 1u) return 0;
    return 1;
}

#endif
