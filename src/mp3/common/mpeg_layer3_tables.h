// ============================================================
// Datei:    mpeg_layer3_tables.h
// Zweck:    Zugriffs-API auf die generierten Codec-Tabellen.
//           Importiert mpeg_layer3_tables_generated.h und stellt
//           typsichere Zugriffsfunktionen bereit.
//           Enthält keine eigene Logik — nur Wrapping.
// Davor:    mpeg_layer3_tables_generated.h  (wird hier inkludiert)
// Danach:   mpeg_layer3_huffman_decoder.h
//           mpeg_layer3_huffman_encoder.h
// ============================================================

#ifndef MPEG_LAYER3_TABLES_H
#define MPEG_LAYER3_TABLES_H

#include "mpeg_layer3_tables_generated.h"
#include "mpeg_layer3_analysis_matrix_generated.h"
#include "mpeg_layer3_synthesis_matrix_generated.h"

/* ------------------------------------------------------------------ */
/* Huffman table access                                               */
/* ------------------------------------------------------------------ */

/*
 * Returns the Huffman table descriptor for the given table index (0-34).
 * Table 0 is the "empty" table (all zeros).
 * Returns NULL for out-of-range index.
 */
static inline const mpeg_layer3_huffman_table *
mpeg_layer3_tables_get_huffman(int table_index)
{
    if (table_index < 0 || table_index >= MPEG_LAYER3_HUFFMAN_TABLE_COUNT)
        return 0;
    return &mpeg_layer3_huffman_tables[table_index];
}

/*
 * Returns the count1 Huffman table (index 32 or 33).
 * These encode quadruples of {v,w,x,y} ∈ {0,1}.
 */
static inline const mpeg_layer3_huffman_table *
mpeg_layer3_tables_get_count1(int count1_table_select)
{
    /* count1table_select: 0 → table 32, 1 → table 33 */
    int idx = 32 + (count1_table_select & 1);
    return &mpeg_layer3_huffman_tables[idx];
}

/* ------------------------------------------------------------------ */
/* Synthesis filterbank prototype filter                              */
/* ------------------------------------------------------------------ */

/*
 * Returns pointer to the 512-tap synthesis prototype filter D[512].
 * Used by the polyphase synthesis filterbank in the decoder.
 */
static inline const float *mpeg_layer3_tables_get_synthesis_filter(void) {
    return mpeg_layer3_synthesis_filter_d;
}

/*
 * Returns pointer to the 512-tap analysis prototype filter C[512].
 * Used by the polyphase analysis filterbank in the encoder.
 * (Mirror of D for the analysis side.)
 */
static inline const float *mpeg_layer3_tables_get_analysis_filter(void) {
    return mpeg_layer3_analysis_filter_c;
}

/* ------------------------------------------------------------------ */
/* DCT-IV twiddle factors for fast filterbank matrixing              */
/* ------------------------------------------------------------------ */

/*
 * 64-point DCT-IV cosine twiddle factors, precomputed from:
 *   cos(π(2k+1)(2n+1)/128), k,n = 0..31
 * Used by both analysis and synthesis filterbank fast matrixing.
 */
static inline const float *mpeg_layer3_tables_get_dct_twiddles(void) {
    return mpeg_layer3_dct_twiddle_factors;
}

/*
 * Returns the 32x64 cosine matrix used by the MP3 analysis filterbank.
 */
static inline const float (*mpeg_layer3_tables_get_analysis_cosine_matrix(void))[64] {
    return mpeg_layer3_analysis_cosine_matrix;
}

static inline const float (*mpeg_layer3_tables_get_synthesis_cosine_matrix(void))[32] {
    return mpeg_layer3_synthesis_cosine_matrix;
}

#endif /* MPEG_LAYER3_TABLES_H */
