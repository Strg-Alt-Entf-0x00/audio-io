// ============================================================
// Datei:    mpeg_layer3_stereo_mode_selector.h
// Zweck:    Wendet den konfigurierten Stereo-Modus auf die Subband-Samples an.
//           Joint Stereo verwendet derzeit Mid/Side ueber das gesamte Signal;
//           Intensity-Stereo ist noch nicht implementiert.
// Davor:    mpeg_layer3_psychoacoustic_model.h
// Danach:   mpeg_layer3_mdct_forward.h
// ============================================================

#ifndef MPEG_LAYER3_STEREO_MODE_SELECTOR_H
#define MPEG_LAYER3_STEREO_MODE_SELECTOR_H

#include <math.h>
#include "../include/mpeg_layer3.h"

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
 * Joint Stereo applies the MS transform to every subband slice. The frame
 * header therefore describes the transform used by all encoded granules.
 */
static inline void mpeg_layer3_stereo_mode_select(
    float                              *subband_l,
    float                              *subband_r,
    const mpeg_layer3_encoder_config   *cfg)
{
    if (cfg->channels < 2) return;

    if (cfg->channel_mode_hint == MPEG_LAYER3_CHANNEL_JOINT_STEREO) {
        mpeg_layer3_stereo_apply_ms(subband_l, subband_r);
        /* Intensity stereo encoding is not implemented. Frames retain
         * Mid/Side encoding and the joint-stereo header does not enable
         * the intensity-stereo mode extension. */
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
