// ============================================================
// Datei:    mpeg_layer3_frequency_inversion.h
// Zweck:    Frequenz-Inversion: bei ungeraden Subbändern jedes
//           zweite Sample (ungerade Zeitindizes) negieren.
//           Korrigiert die Aliasing-Artefakte der Polyphasen-
//           Synthese-Filterbank.
// Davor:    mpeg_layer3_mdct_inverse.h
// Danach:   mpeg_layer3_polyphase_synthesis_filter.h
// ============================================================

#ifndef MPEG_LAYER3_FREQUENCY_INVERSION_H
#define MPEG_LAYER3_FREQUENCY_INVERSION_H

/*
 * Apply frequency inversion to time_samples[32][18].
 *
 * Rule: for odd subbands (sb = 1,3,5,...,31),
 *       negate samples at odd time indices (i = 1,3,5,...,17).
 */
static inline void mpeg_layer3_frequency_invert_limit(
    float time_samples[32][18],
    int   active_sb)
{
    if (active_sb > 32) active_sb = 32;
    for (int sb = 1; sb < active_sb; sb += 2) {
        for (int i = 1; i < 18; i += 2) {
            time_samples[sb][i] = -time_samples[sb][i];
        }
    }
}

static inline void mpeg_layer3_frequency_invert(float time_samples[32][18]) {
    mpeg_layer3_frequency_invert_limit(time_samples, 32);
}

#endif /* MPEG_LAYER3_FREQUENCY_INVERSION_H */
