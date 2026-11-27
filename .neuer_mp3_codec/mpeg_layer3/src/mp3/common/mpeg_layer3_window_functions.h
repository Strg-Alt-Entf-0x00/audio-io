// ============================================================
// Datei:    mpeg_layer3_window_functions.h
// Zweck:    MDCT-Fensterfunktionen für long/start/stop/short Blocktypen,
//           direkt aus der geschlossenen Sinus-Formel berechnet
//           (kein Abschreiben aus Tabellen — sauberster möglicher Fall).
// Davor:    — (wird von forward_mdct.h und mdct_inverse.h genutzt)
// Danach:   mpeg_layer3_mdct_forward.h
//           mpeg_layer3_mdct_inverse.h
// ============================================================

#ifndef MPEG_LAYER3_WINDOW_FUNCTIONS_H
#define MPEG_LAYER3_WINDOW_FUNCTIONS_H

#include <math.h>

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

/* ------------------------------------------------------------------ */
/* Long window: w[i] = sin(π/36 · (i + 0.5)),  i = 0..35            */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_window_long(float w[36]) {
    for (int i = 0; i < 36; ++i)
        w[i] = (float)sin(M_PI / 36.0 * (i + 0.5));
}

/* ------------------------------------------------------------------ */
/* Start window (long-to-short transition)                            */
/*   i =  0..17: sin(π/36 · (i + 0.5))                              */
/*   i = 18..23: 1.0                                                  */
/*   i = 24..29: sin(π/12 · (i - 18 + 0.5))                         */
/*   i = 30..35: 0.0                                                  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_window_start(float w[36]) {
    int i;
    for (i =  0; i < 18; ++i) w[i] = (float)sin(M_PI / 36.0 * (i + 0.5));
    for (i = 18; i < 24; ++i) w[i] = 1.0f;
    for (i = 24; i < 30; ++i) w[i] = (float)sin(M_PI / 12.0 * (i - 18 + 0.5));
    for (i = 30; i < 36; ++i) w[i] = 0.0f;
}

/* ------------------------------------------------------------------ */
/* Short window: w[i] = sin(π/12 · (i + 0.5)),  i = 0..11           */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_window_short(float w[12]) {
    for (int i = 0; i < 12; ++i)
        w[i] = (float)sin(M_PI / 12.0 * (i + 0.5));
}

/* ------------------------------------------------------------------ */
/* Stop window (short-to-long transition)                             */
/*   i =  0.. 5: 0.0                                                  */
/*   i =  6..11: sin(π/12 · (i - 6 + 0.5))                          */
/*   i = 12..17: 1.0                                                  */
/*   i = 18..35: sin(π/36 · (i + 0.5))                              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_window_stop(float w[36]) {
    int i;
    for (i =  0; i <  6; ++i) w[i] = 0.0f;
    for (i =  6; i < 12; ++i) w[i] = (float)sin(M_PI / 12.0 * (i - 6 + 0.5));
    for (i = 12; i < 18; ++i) w[i] = 1.0f;
    for (i = 18; i < 36; ++i) w[i] = (float)sin(M_PI / 36.0 * (i + 0.5));
}

/* ------------------------------------------------------------------ */
/* Dispatch by window type (36-sample output; short fills [0..11])   */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_window_compute(
    mpeg_layer3_window_type type, float w[36])
{
    switch (type) {
        case WINDOW_LONG:  mpeg_layer3_window_long(w);  break;
        case WINDOW_START: mpeg_layer3_window_start(w); break;
        case WINDOW_STOP:  mpeg_layer3_window_stop(w);  break;
        case WINDOW_SHORT:
            mpeg_layer3_window_short(w);   /* fills [0..11] only */
            break;
    }
}

/* ------------------------------------------------------------------ */
/* Antialias butterfly coefficients cs[8], ca[8]                     */
/* ISO/IEC 11172-3 §2.4.3.4.11                                       */
/* c[i] = 1 / sqrt(1 + ci²),  ca[i] = ci / sqrt(1 + ci²)           */
/* where ci = { 0.6,0.535,0.33,0.185,0.095,0.041,0.0142,0.0037 } */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_antialias_coeffs(float cs[8], float ca[8]) {
    static const double ci[8] = {
        0.6, 0.535, 0.33, 0.185, 0.095, 0.041, 0.0142, 0.0037
    };
    for (int i = 0; i < 8; ++i) {
        double norm = 1.0 / sqrt(1.0 + ci[i] * ci[i]);
        cs[i] = (float)norm;
        ca[i] = (float)(ci[i] * norm);
    }
}

#endif /* MPEG_LAYER3_WINDOW_FUNCTIONS_H */
