/* jocdump - Dolby Atmos (JOC) metadata of an E-AC-3 elementary stream, using src/libjoc (no AviSynth needed).
 *
 *   jocdump file.eac3                  summary (EMDF / JOC / OAMD statistics, like tests/eac3/atmos_info.py)
 *   jocdump --dump file.eac3           every value per access unit, in the format of tests/joc/joc_ref.py
 *   jocdump --calibrate file.eac3      parses every frame under each open reading of the standard and reports
 *                                      which one fits the stream exactly (see README, "Atmos (JOC)")
 * options: --frames N   --oamd-opts K (0..3)   --emdf-mode spec|varbits|auto (default auto)
 *
 * Exit code: 0 when every container found parsed exactly, 1 otherwise, 2 on usage / file errors. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "emdf.h"
#include "joc.h"
#include "oamd.h"
#include "eac3dec.h"
#include "a52.h"

typedef struct { int dump, calibrate, frames, oamd_opts, emdf_mode; } options_t;

static size_t frame_size(const uint8_t *p, size_t avail, int *independent0)
{
    eac3_info_t ei;
    int r, flags, sr, br;
    *independent0 = 0;
    if (avail < 8 || p[0] != 0x0B || p[1] != 0x77) return 0;
    r = eac3_parse_syncinfo(p, (int)(avail > 0x7fffffff ? 0x7fffffff : avail), &ei);
    if (r < 0) r = a52_syncinfo((uint8_t *)p, &flags, &sr, &br);   /* AC-3 core (e.g. before a dependent substream) */
    else if (r > 0) *independent0 = ei.strmtyp != 1 && ei.substreamid == 0;
    if (r <= 0 || (size_t)r > avail) { *independent0 = 0; return 0; }  /* the header size is not checked by the parsers */
    if (ei.strmtyp == 0 && ei.bsid <= 10) *independent0 = 1;
    return (size_t)r;
}

static void dump_joc(const joc_frame_t *j)
{
    int o, dp, ch, pb, k, opts[2] = { 0, 7 };
    static joc_matrix_t dq;
    printf("joc dmx=%d ch=%d objects=%d ext=%d clipgain=%d,%d seq=%d exact=%d\n", j->dmx_config, j->num_channels,
           j->num_objects, j->ext_config, j->clipgain_x, j->clipgain_y, j->seq_count, j->exact);
    for (o = 0; o < j->num_objects; o++) {
        if (!j->present[o]) { printf("joc_obj %d present=0\n", o); continue; }
        printf("joc_obj %d present=1 bands=%d sparse=%d quant=%d slope=%d dpoints=%d offsets=", o, j->num_bands[o],
               j->sparse[o], j->quant_idx[o], j->slope[o], j->num_dpoints[o]);
        if (!j->slope[o]) printf("-");
        else for (dp = 0; dp < j->num_dpoints[o]; dp++) printf(dp ? ",%d" : "%d", j->offset_ts[o][dp]);
        printf("\n");
        for (dp = 0; dp < j->num_dpoints[o]; dp++) {
            printf("joc_val %d %d ", o, dp);
            if (j->sparse[o]) {
                printf("idx=");
                for (pb = 0; pb < j->num_bands[o]; pb++) printf(pb ? ",%d" : "%d", j->chan_idx[o][dp][pb]);
                printf(" vec=");
                for (pb = 0; pb < j->num_bands[o]; pb++) printf(pb ? ",%d" : "%d", j->vec[o][dp][pb]);
            } else {
                printf("mtx=");
                for (ch = 0; ch < j->num_channels; ch++) {
                    if (ch) printf(";");
                    for (pb = 0; pb < j->num_bands[o]; pb++) printf(pb ? ",%d" : "%d", j->mtx[o][dp][ch][pb]);
                }
            }
            printf("\n");
        }
    }
    for (k = 0; k < 2; k++) {
        joc_dequantize(j, opts[k], dq);
        for (o = 0; o < j->num_objects; o++) {
            if (!j->present[o]) continue;
            for (dp = 0; dp < j->num_dpoints[o]; dp++) {
                printf("joc_dq %d %d %d ", opts[k], o, dp);
                for (ch = 0; ch < j->num_channels; ch++) {
                    if (ch) printf(";");
                    for (pb = 0; pb < j->num_bands[o]; pb++) printf(pb ? ",%.6f" : "%.6f", dq[o][dp][ch][pb]);
                }
                printf("\n");
            }
        }
    }
}

static void dump_oamd(const oamd_t *m)
{
    int b, j, i;
    printf("oamd count=%d dyn_only=%d lfe=%d beds=", m->object_count, m->dyn_only, m->lfe_present);
    if (!m->num_bed_objects) printf("-");
    for (i = 0; i < m->num_bed_objects; i++) printf(i ? ",%s" : "%s", oamd_label_name(m->bed_labels[i]));
    printf(" isf=%d dynamic=%d consistent=%d exact=%d\n", m->num_isf_objects, m->num_dynamic, m->counts_consistent,
           m->elements_exact && m->payload_exact);
    printf("oamd_t so=%d blocks=%d off=", m->sample_offset, m->num_blocks);
    for (b = 0; b < m->num_blocks; b++) printf(b ? ",%d" : "%d", m->block_offset[b]);
    printf(" ramp=");
    for (b = 0; b < m->num_blocks; b++) printf(b ? ",%d" : "%d", m->ramp[b]);
    printf("\n");
    for (b = 0; b < m->num_blocks; b++)
        for (j = 0; j < m->object_count && j < OAMD_MAX_OBJECTS; j++) {
            const oamd_object_t *o = &m->blk[b][j];
            printf("oamd_o %d %d a=%d g=%.1f p=%.4f x=%.4f y=%.4f z=%.4f d=%d:%.1f size=%.4f,%.4f,%.4f zone=%d:%d "
                   "scr=%d:%.3f:%.2f snap=%d\n", b, j, o->active, o->gain_db, o->priority, o->x, o->y, o->z,
                   o->distance_specified, o->distance_factor, o->width, o->depth, o->height, o->zone,
                   o->enable_elevation, o->screen_ref, o->screen_factor, o->depth_factor, o->snap);
        }
}

typedef struct {
    long aus, with_emdf, mode_count[2], joc_frames, joc_exact, joc_unsupported, oamd_frames;
    long oamd_ok[4], oamd_consistent[4], oamd_exact[4];
    long objects_hist[JOC_MAX_OBJECTS + 1], seq_consecutive, seq_pairs, last_seq;
    int first_dmx, first_count, first_dyn_only;
} stats_t;

static int process_au(const uint8_t *data, size_t pos, size_t len, long au, const options_t *op, stats_t *s,
                      oamd_t *oamd[4])
{
    emdf_container_t c;
    const emdf_payload_t *pj, *po;
    int all_exact = 1, k;
    /* the container is in the last substream holding one (8.2): scan the substreams from the last one */
    size_t q = pos, starts[64]; int n = 0, found = 0, dummy;
    while (q < pos + len && n < 64) { size_t f = frame_size(data + q, pos + len - q, &dummy); if (!f) break; starts[n++] = q; q += f; }
    for (k = n - 1; k >= 0 && !found; k--) {
        size_t f = (k + 1 < n ? starts[k + 1] : q) - starts[k];
        if (emdf_find(data + starts[k], f, op->emdf_mode, &c)) {
            /* make the payload positions absolute in `data` */
            int i;
            for (i = 0; i < c.npayloads; i++) c.p[i].bitpos += starts[k] * 8;
            found = 1;
        }
    }
    s->aus++;
    if (!found) { if (op->dump) printf("frame %ld emdf=none\n", au); return 1; }
    s->with_emdf++; s->mode_count[c.codecdata_mode]++;
    if (op->dump) printf("frame %ld emdf=ok codecdata=%d\n", au, c.codecdata_mode);
    pj = emdf_payload(&c, EMDF_PAYLOAD_JOC);
    po = emdf_payload(&c, EMDF_PAYLOAD_OAMD);
    if (pj) {
        static joc_frame_t j;
        int r = joc_parse(data, pj->bitpos, pj->size, &j);
        s->joc_frames++;
        if (r == JOC_UNSUPPORTED) s->joc_unsupported++;
        else if (r == JOC_OK) {
            if (j.exact) s->joc_exact++; else all_exact = 0;
            if (s->joc_frames == 1) s->first_dmx = j.dmx_config;
            s->objects_hist[j.num_objects]++;
            if (s->joc_frames > 1) { s->seq_pairs++; if (j.seq_count == s->last_seq % 1023 + 1) s->seq_consecutive++; }
            s->last_seq = j.seq_count;
            if (op->dump) dump_joc(&j);
        } else all_exact = 0;
    }
    if (po) {
        s->oamd_frames++;
        for (k = 0; k < 4; k++) {
            int ok;
            if (!op->calibrate && k != op->oamd_opts) continue;
            ok = oamd_parse(data, po->bitpos, po->size, k, oamd[k]);
            if (ok) s->oamd_ok[k]++;
            if (ok && oamd[k]->counts_consistent) s->oamd_consistent[k]++;
            if (ok && oamd[k]->elements_exact && oamd[k]->payload_exact) s->oamd_exact[k]++;
            if (k == op->oamd_opts) {
                if (!(ok && oamd[k]->elements_exact && oamd[k]->payload_exact)) all_exact = 0;
                if (s->oamd_frames == 1) { s->first_count = oamd[k]->object_count; s->first_dyn_only = oamd[k]->dyn_only; }
                if (op->dump && ok) dump_oamd(oamd[k]);
            }
        }
    }
    return all_exact;
}

int main(int argc, char **argv)
{
    options_t op = { 0, 0, 0, 0, EMDF_CODECDATA_AUTO };
    const char *path = NULL;
    FILE *f;
    uint8_t *data;
    long size, au = -1;
    size_t pos = 0, au_start = 0;
    int i, exact = 1;
    static stats_t s;
    oamd_t *oamd[4];

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dump")) op.dump = 1;
        else if (!strcmp(argv[i], "--calibrate")) op.calibrate = 1;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) op.frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--oamd-opts") && i + 1 < argc) op.oamd_opts = atoi(argv[++i]) & 3;
        else if (!strcmp(argv[i], "--emdf-mode") && i + 1 < argc) {
            i++;
            op.emdf_mode = !strcmp(argv[i], "spec") ? EMDF_CODECDATA_SPEC : !strcmp(argv[i], "varbits") ? EMDF_CODECDATA_VARBITS
                                                                                                       : EMDF_CODECDATA_AUTO;
        } else if (argv[i][0] == '-') { fprintf(stderr, "unknown option %s\n", argv[i]); return 2; }
        else path = argv[i];
    }
    if (!path) {
        fprintf(stderr, "usage: jocdump [--dump | --calibrate] [--frames N] [--oamd-opts 0..3] "
                        "[--emdf-mode spec|varbits|auto] file.eac3\n");
        return 2;
    }
    f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 2; }
    fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
    data = (uint8_t *)malloc(size > 0 ? (size_t)size : 1);
    if (!data || fread(data, 1, (size_t)size, f) != (size_t)size) { fprintf(stderr, "read error\n"); return 2; }
    fclose(f);
    for (i = 0; i < 4; i++) { oamd[i] = (oamd_t *)malloc(sizeof(oamd_t)); oamd_reset(oamd[i]); }

    /* access units: an independent frame with substream id 0 starts a new one */
    while (pos + 8 <= (size_t)size) {
        int ind0;
        size_t fs = frame_size(data + pos, (size_t)size - pos, &ind0);
        if (!fs || pos + fs > (size_t)size) { pos++; continue; }          /* resync on garbage */
        if (ind0) {
            if (au >= 0) exact &= process_au(data, au_start, pos - au_start, au, &op, &s, oamd);
            au++; au_start = pos;
            if (op.frames && au >= op.frames) { au = -2; break; }
        }
        pos += fs;
    }
    if (au >= 0) exact &= process_au(data, au_start, pos - au_start, au, &op, &s, oamd);

    if (!op.dump) {
        int k;
        printf("access units              : %ld\n", s.aus);
        printf("with an EMDF container    : %ld (codecdatae read as: spec 8 bits %ld, variable_bits(8) %ld)\n",
               s.with_emdf, s.mode_count[0], s.mode_count[1]);
        if (s.joc_frames) {
            printf("JOC payloads              : %ld, exact %ld, unsupported config %ld; downmix config %d; objects:",
                   s.joc_frames, s.joc_exact, s.joc_unsupported, s.first_dmx);
            for (k = 1; k <= JOC_MAX_OBJECTS; k++) if (s.objects_hist[k]) printf(" %d (x%ld)", k, s.objects_hist[k]);
            printf("\n                            seq_count consecutive %ld/%ld\n", s.seq_consecutive, s.seq_pairs);
        }
        if (s.oamd_frames) {
            printf("OAMD payloads             : %ld, object_count %d, dyn_only %d\n", s.oamd_frames, s.first_count,
                   s.first_dyn_only);
            for (k = 0; k < 4; k++) {
                if (!op.calibrate && k != op.oamd_opts) continue;
                printf("  oamd-opts %d (%s, render %s): parsed %ld, counts consistent %ld, exact %ld\n", k,
                       k & 1 ? "array[0]=first bit" : "array[i]=bit 2^i", k & 2 ? "table 31" : "syntax 5.5.11",
                       s.oamd_ok[k], s.oamd_consistent[k], s.oamd_exact[k]);
            }
        }
        if (op.calibrate && s.oamd_frames) {
            int best = -1; long bs = -1;
            for (k = 0; k < 4; k++) { long sc = s.oamd_exact[k] * 2 + s.oamd_consistent[k]; if (sc > bs) { bs = sc; best = k; } }
            printf("calibration: best oamd-opts = %d%s\n", best,
                   s.oamd_exact[best] == s.oamd_frames ? " (every frame exact)" : " (NOT every frame exact: check)");
            exact = s.oamd_exact[best] == s.oamd_frames && s.joc_exact + s.joc_unsupported == s.joc_frames;
        }
    }
    for (i = 0; i < 4; i++) free(oamd[i]);
    free(data);
    return exact ? 0 : 1;
}
