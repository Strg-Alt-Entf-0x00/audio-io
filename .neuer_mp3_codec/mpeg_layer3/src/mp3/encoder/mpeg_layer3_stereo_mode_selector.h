// ============================================================
// Datei:    mpeg_layer3_stereo_mode_selector.h
// Zweck:    Entscheidet granularfein welcher Stereo-Modus verwendet
//           wird: LR, Mid/Side, Intensity-Stereo oder kombiniert.
//           MS: sparend wenn L≈R (Mitte dominant).
//           Intensity: für hochfrequente sfb, wo Phaseninformation
//           perzeptiv irrelevant wird.
// Davor:    mpeg_layer3_psychoacoustic_model.h
// Danach:   mpeg_layer3_mdct_forward.h
// ============================================================

#ifndef MPEG_LAYER3_STEREO_MODE_SELECTOR_H
#define MPEG_LAYER3_STEREO_MODE_SELECTOR_H

#include <math.h>
#include "../../../include/mpeg_layer3.h"

/* ------------------------------------------------------------------ */
/* MS stereo decision                                                 */
/* ------------------------------------------------------------------ */

/*
 * Returns 1 if Mid/Side coding saves bits for this granule.
 *
 * Decision criterion: if the Mid-channel energy is significantly
 * less than the Left+Right energy, MS saves bits.
 *
 *   mid[sb]  = (left[sb] + right[sb]) / 2
 *   side[sb] = (left[sb] - right[sb]) / 2
 *   if sum(side²) < sum(left²) + sum(right²) → MS preferred
 */
static inline int mpeg_layer3_stereo_should_use_ms(
    const float *subband_l,   /* 32 subband samples */
    const float *subband_r)
{
    float lr_energy = 0.0f, ms_energy = 0.0f;
    for (int sb = 0; sb < 32; ++sb) {
        float l = subband_l[sb], r = subband_r[sb];
        lr_energy += l*l + r*r;
        float m = (l + r) * 0.5f, s = (l - r) * 0.5f;
        ms_energy += m*m + s*s;
    }
    /* MS saves bits when the mid/side representation has less energy */
    return ms_energy < lr_energy * 0.95f;
}

/*
 * Apply the MS transform to subband samples in place.
 *   subband_l → mid  = (L + R) / √2
 *   subband_r → side = (L - R) / √2
 */
static inline void mpeg_layer3_stereo_apply_ms(
    float *subband_l, float *subband_r)
{
    static const float INV_SQRT2 = 0.70710678118654752440f;
    for (int sb = 0; sb < 32; ++sb) {
        float l = subband_l[sb], r = subband_r[sb];
        subband_l[sb] = (l + r) * INV_SQRT2;
        subband_r[sb] = (l - r) * INV_SQRT2;
    }
}

/*
 * Main stereo mode selection entry point.
 * May modify subband samples in place (MS transform).
 *
 * cfg->channel_mode_hint is the user's preference; the encoder may
 * override it per granule for joint stereo.
 */
static inline void mpeg_layer3_stereo_mode_select(
    float                              *subband_l,
    float                              *subband_r,
    const mpeg_layer3_encoder_config   *cfg)
{
    if (cfg->channels < 2) return;

    if (cfg->channel_mode_hint == MPEG_LAYER3_CHANNEL_JOINT_STEREO) {
        if (mpeg_layer3_stereo_should_use_ms(subband_l, subband_r)) {
            mpeg_layer3_stereo_apply_ms(subband_l, subband_r);
        }
        /* TODO: intensity stereo for high-frequency sfb. */
    }
}

static inline void mpeg_layer3_stereo_mode_select_slices(
    float                             subband_l[18][32],
    float                             subband_r[18][32],
    const mpeg_layer3_encoder_config *cfg)
{
    for (int time = 0; time < 18; ++time)
        mpeg_layer3_stereo_mode_select(subband_l[time], subband_r[time], cfg);
}

#endif /* MPEG_LAYER3_STEREO_MODE_SELECTOR_H */
