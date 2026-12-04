// ============================================================
// Datei:    mpeg_layer3_window_functions.h
// Zweck:    MDCT-Fensterfunktionen für long/start/stop/short Blocktypen
//           sowie Antialias-Koeffizienten als vorberechnete Tabellen.
// Davor:    — (wird von forward_mdct.h und mdct_inverse.h genutzt)
// Danach:   mpeg_layer3_mdct_forward.h
//           mpeg_layer3_mdct_inverse.h
// ============================================================

#ifndef MPEG_LAYER3_WINDOW_FUNCTIONS_H
#define MPEG_LAYER3_WINDOW_FUNCTIONS_H

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ */
/* Window types matching ISO/IEC 11172-3 §2.4.3.4.10.3               */
/* ------------------------------------------------------------------ */

typedef enum {
    WINDOW_LONG  = 0,   /* normal 36-sample window                    */
    WINDOW_START = 1,   /* long-to-short transition                   */
    WINDOW_SHORT = 2,   /* short 12-sample window (3× per granule)    */
    WINDOW_STOP  = 3,   /* short-to-long transition                   */
} mpeg_layer3_window_type;

static const float mpeg_layer3_win_long_tbl[36] = {
    0.043619387f, 0.130526192f, 0.216439614f, 0.300705800f, 0.382683432f, 0.461748613f,
    0.537299608f, 0.608761429f, 0.675590208f, 0.737277337f, 0.793353340f, 0.843391446f,
    0.887010833f, 0.923879533f, 0.953716951f, 0.976296007f, 0.991444861f, 0.999048222f,
    0.999048222f, 0.991444861f, 0.976296007f, 0.953716951f, 0.923879533f, 0.887010833f,
    0.843391446f, 0.793353340f, 0.737277337f, 0.675590208f, 0.608761429f, 0.537299608f,
    0.461748613f, 0.382683432f, 0.300705800f, 0.216439614f, 0.130526192f, 0.043619387f
};

static const float mpeg_layer3_win_start_tbl[36] = {
    0.043619387f, 0.130526192f, 0.216439614f, 0.300705800f, 0.382683432f, 0.461748613f,
    0.537299608f, 0.608761429f, 0.675590208f, 0.737277337f, 0.793353340f, 0.843391446f,
    0.887010833f, 0.923879533f, 0.953716951f, 0.976296007f, 0.991444861f, 0.999048222f,
    1.000000000f, 1.000000000f, 1.000000000f, 1.000000000f, 1.000000000f, 1.000000000f,
    0.991444861f, 0.923879533f, 0.793353340f, 0.608761429f, 0.382683432f, 0.130526192f,
    0.000000000f, 0.000000000f, 0.000000000f, 0.000000000f, 0.000000000f, 0.000000000f
};

static const float mpeg_layer3_win_stop_tbl[36] = {
    0.000000000f, 0.000000000f, 0.000000000f, 0.000000000f, 0.000000000f, 0.000000000f,
    0.130526192f, 0.382683432f, 0.608761429f, 0.793353340f, 0.923879533f, 0.991444861f,
    1.000000000f, 1.000000000f, 1.000000000f, 1.000000000f, 1.000000000f, 1.000000000f,
    0.999048222f, 0.991444861f, 0.976296007f, 0.953716951f, 0.923879533f, 0.887010833f,
    0.843391446f, 0.793353340f, 0.737277337f, 0.675590208f, 0.608761429f, 0.537299608f,
    0.461748613f, 0.382683432f, 0.300705800f, 0.216439614f, 0.130526192f, 0.043619387f
};

static const float mpeg_layer3_win_short_tbl[12] = {
    0.130526192f, 0.382683432f, 0.608761429f, 0.793353340f, 0.923879533f, 0.991444861f,
    0.991444861f, 0.923879533f, 0.793353340f, 0.608761429f, 0.382683432f, 0.130526192f
};

static const float mpeg_layer3_aa_cs_tbl[8] = {
    0.857492926f, 0.881741997f, 0.949628649f, 0.983314592f,
    0.995517816f, 0.999160558f, 0.999899195f, 0.999993155f
};

static const float mpeg_layer3_aa_ca_tbl[8] = {
    0.514495755f, 0.471731969f, 0.313377454f, 0.181913200f,
    0.094574193f, 0.040965583f, 0.014198569f, 0.003699975f
};

static inline const float *mpeg_layer3_window_get(mpeg_layer3_window_type type) {
    switch (type) {
        case WINDOW_START: return mpeg_layer3_win_start_tbl;
        case WINDOW_STOP:  return mpeg_layer3_win_stop_tbl;
        case WINDOW_SHORT: return mpeg_layer3_win_short_tbl;
        case WINDOW_LONG:
        default:           return mpeg_layer3_win_long_tbl;
    }
}

static inline void mpeg_layer3_window_long(float w[36]) {
    memcpy(w, mpeg_layer3_win_long_tbl, sizeof(mpeg_layer3_win_long_tbl));
}

static inline void mpeg_layer3_window_start(float w[36]) {
    memcpy(w, mpeg_layer3_win_start_tbl, sizeof(mpeg_layer3_win_start_tbl));
}

static inline void mpeg_layer3_window_short(float w[12]) {
    memcpy(w, mpeg_layer3_win_short_tbl, sizeof(mpeg_layer3_win_short_tbl));
}

static inline void mpeg_layer3_window_stop(float w[36]) {
    memcpy(w, mpeg_layer3_win_stop_tbl, sizeof(mpeg_layer3_win_stop_tbl));
}

static inline void mpeg_layer3_window_compute(
    mpeg_layer3_window_type type, float w[36])
{
    switch (type) {
        case WINDOW_LONG:  mpeg_layer3_window_long(w);  break;
        case WINDOW_START: mpeg_layer3_window_start(w); break;
        case WINDOW_STOP:  mpeg_layer3_window_stop(w);  break;
        case WINDOW_SHORT: mpeg_layer3_window_short(w); break;
    }
}

static inline void mpeg_layer3_antialias_coeffs(float cs[8], float ca[8]) {
    memcpy(cs, mpeg_layer3_aa_cs_tbl, sizeof(mpeg_layer3_aa_cs_tbl));
    memcpy(ca, mpeg_layer3_aa_ca_tbl, sizeof(mpeg_layer3_aa_ca_tbl));
}

#endif /* MPEG_LAYER3_WINDOW_FUNCTIONS_H */
