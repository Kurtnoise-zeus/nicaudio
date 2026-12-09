/* joc_tables.h - declarations of the normative tables of ETSI TS 103 420, defined in ts_103420_tables.c.
 * ts_103420_tables.c is the file distributed by ETSI with the standard (ts_103420v010201p0.zip), kept unmodified. */
#ifndef NIC_JOC_TABLES_H
#define NIC_JOC_TABLES_H

#ifdef __cplusplus
extern "C" {
#endif

/* Annex A.1: Huffman trees. Entry [node][bit]: > 0 next node, <= 0 leaf with value -entry-1 (pseudocode 4). */
extern const int joc_huff_code_coarse_generic[][2];        /* mode 0, MTX  (96 values)  */
extern const int joc_huff_code_fine_generic[][2];          /* mode 1, MTX  (192 values) */
extern const int joc_huff_code_coarse_coeff_sparse[][2];   /* mode 0, VEC  (96 values)  */
extern const int joc_huff_code_fine_coeff_sparse[][2];     /* mode 1, VEC  (192 values) */
extern const int joc_huff_code_5ch_pos_index_sparse[][2];  /* 5 channels, IDX */
extern const int joc_huff_code_7ch_pos_index_sparse[][2];  /* 7 channels, IDX */

/* Clause 7.4: QMF prototype window QWIN, 640 coefficients */
extern const float prot64[640];

#ifdef __cplusplus
}
#endif
#endif
