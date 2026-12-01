// ============================================================
// Datei:    mpeg_layer3_stereo_reconstruction.h
// Zweck:    Stereo-Dekodierung: Mid/Side und Intensity-Stereo.
//           MS: L = (M+S)/√2, R = (M-S)/√2
//           MPEG-1 und MPEG-2/2.5 Intensity fuer Long/Short/Mixed-Blocks.
// Davor:    mpeg_layer3_short_block_reorder.h
// Danach:   mpeg_layer3_antialias_reduction.h
// ============================================================

#ifndef MPEG_LAYER3_STEREO_RECONSTRUCTION_H
#define MPEG_LAYER3_STEREO_RECONSTRUCTION_H

#include <math.h>
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_frame_header_parser.h"

#ifndef M_SQRT1_2
#define M_SQRT1_2 0.70710678118654752440f
#endif

/* MPEG-1 intensity positions 0..6: is_ratio[i] = tan(i * pi / 12).
 * Positions above 6 disable intensity stereo. */
static const float mpeg_layer3_is_ratio_table[7] = {
    0.0f,
    (float)(0.26794919243112270647),  /* tan(π/12)  */
    (float)(0.57735026918962576451),  /* tan(2π/12) */
    1.0f,                             /* tan(3π/12) */
    (float)(1.73205080756887729353),  /* tan(4π/12) */
    (float)(3.73205080756887729353),  /* tan(5*pi/12) */
    1e10f                             /* approximates tan(pi/2) */
};

/*
 * Apply MS stereo to the range [start, end) of xr_l (mid) and xr_r (side).
 * After this: xr_l = L, xr_r = R.
 */
static inline void mpeg_layer3_ms_stereo_apply(
    float *xr_l, float *xr_r, int start, int end)
{
    for (int i = start; i < end; ++i) {
        float m = xr_l[i];
        float s = xr_r[i];
        xr_l[i] = (m + s) * (float)M_SQRT1_2;
        xr_r[i] = (m - s) * (float)M_SQRT1_2;
    }
}

/*
 * Apply Intensity stereo to scalefactor band [start, end).
 * is_pos: intensity position (0-6) from the *right* channel scalefactor.
 * xr_l (left/mid channel) contributes; xr_r is derived from it.
 */
static inline void mpeg_layer3_intensity_stereo_apply(
    float *xr_l, float *xr_r, int start, int end, int is_pos)
{
    if (is_pos >= 7) return;
    float ratio = mpeg_layer3_is_ratio_table[is_pos];
    float k_l   = 1.0f / (1.0f + ratio);
    float k_r   = ratio * k_l;
    for (int i = start; i < end; ++i) {
        float left   = xr_l[i];
        xr_l[i] = left * k_l;
        xr_r[i] = left * k_r;
    }
}

static inline void mpeg_layer3_mpeg1_long_stereo_reconstruct(
    int            sfb_idx,
    int            ms,
    int            intensity_stereo,
    const int     *right_scalefac,
    float         *xr_l,
    float         *xr_r)
{
    const uint16_t *bands = mpeg_layer3_sfb_long[sfb_idx];
    const int band_count = 22;
    int highest_nonzero_right_band = -1;

    for (int sfb = 0; sfb < band_count; ++sfb) {
        for (int i = bands[sfb]; i < bands[sfb + 1]; ++i) {
            if (xr_r[i] != 0.0f) {
                highest_nonzero_right_band = sfb;
                break;
            }
        }
    }

    for (int sfb = 0; sfb < band_count; ++sfb) {
        int start = bands[sfb];
        int end = bands[sfb + 1];
        int sf_band = sfb < 21 ? sfb : 20;
        int is_pos = right_scalefac[sf_band];

        if (intensity_stereo &&
            sfb > highest_nonzero_right_band && is_pos < 7) {
            mpeg_layer3_intensity_stereo_apply(
                xr_l, xr_r, start, end, is_pos);
        } else if (ms) {
            mpeg_layer3_ms_stereo_apply(xr_l, xr_r, start, end);
        }
    }
}

static inline int mpeg_layer3_short_sample_index(int line, int window) {
    return (line / 6) * 18 + window * 6 + (line % 6);
}

static inline void mpeg_layer3_mpeg1_short_stereo_reconstruct(
    int            sfb_idx,
    int            ms,
    int            intensity_stereo,
    int            mixed_block,
    const int     *right_scalefac,
    float         *xr_l,
    float         *xr_r)
{
    const uint16_t *long_bands = mpeg_layer3_sfb_long[sfb_idx];
    const uint16_t *short_bands = mpeg_layer3_sfb_short[sfb_idx];
    const int long_band_count = mixed_block ? 8 : 0;
    int highest_nonzero_right_band = -1;

    for (int sfb = 0; sfb < long_band_count; ++sfb) {
        for (int i = long_bands[sfb]; i < long_bands[sfb + 1]; ++i) {
            if (xr_r[i] != 0.0f) {
                highest_nonzero_right_band = sfb;
                break;
            }
        }
    }

    for (int sfb = 0; sfb < long_band_count; ++sfb) {
        int start = long_bands[sfb];
        int end = long_bands[sfb + 1];
        int is_pos = right_scalefac[sfb];
        if (intensity_stereo &&
            sfb > highest_nonzero_right_band && is_pos < 7) {
            mpeg_layer3_intensity_stereo_apply(
                xr_l, xr_r, start, end, is_pos);
        } else if (ms) {
            mpeg_layer3_ms_stereo_apply(xr_l, xr_r, start, end);
        }
    }

    int short_sfb_start = mixed_block ? 3 : 0;
    const int short_band_count = 13;
    for (int window = 0; window < 3; ++window) {
        highest_nonzero_right_band = -1;
        for (int sfb = short_sfb_start; sfb < short_band_count; ++sfb) {
            for (int line = short_bands[sfb];
                 line < short_bands[sfb + 1]; ++line) {
                int index = mpeg_layer3_short_sample_index(line, window);
                if (xr_r[index] != 0.0f) {
                    highest_nonzero_right_band = sfb;
                    break;
                }
            }
        }

        for (int sfb = short_sfb_start; sfb < short_band_count; ++sfb) {
            int is_pos = sfb < 12
                ? right_scalefac[21 + sfb * 3 + window] : 7;
            int use_intensity = intensity_stereo &&
                sfb < 12 &&
                sfb > highest_nonzero_right_band && is_pos < 7;
            float ratio = use_intensity
                ? mpeg_layer3_is_ratio_table[is_pos] : 0.0f;
            float k_l = 1.0f / (1.0f + ratio);
            float k_r = ratio * k_l;

            for (int line = short_bands[sfb];
                 line < short_bands[sfb + 1]; ++line) {
                int index = mpeg_layer3_short_sample_index(line, window);
                if (use_intensity) {
                    float left = xr_l[index];
                    xr_l[index] = left * k_l;
                    xr_r[index] = left * k_r;
                } else if (ms) {
                    float mid = xr_l[index];
                    float side = xr_r[index];
                    xr_l[index] = (mid + side) * (float)M_SQRT1_2;
                    xr_r[index] = (mid - side) * (float)M_SQRT1_2;
                }
            }
        }
    }
}

static inline void mpeg_layer3_lsf_intensity_stereo_apply(
    float *xr_l, float *xr_r, int start, int end,
    int is_pos, int intensity_scale)
{
    if (is_pos == 0) {
        for (int i = start; i < end; ++i)
            xr_r[i] = xr_l[i];
        return;
    }
    if (is_pos > 30) return;

    int exponent = (is_pos + 1) / 2;
    float opposite = powf(2.0f,
        -(float)exponent * (intensity_scale ? 0.5f : 0.25f));
    for (int i = start; i < end; ++i) {
        float left = xr_l[i];
        if (is_pos & 1)
            xr_l[i] = left * opposite;
        else
            xr_r[i] = left * opposite;
        if (is_pos & 1)
            xr_r[i] = left;
    }
}

static inline void mpeg_layer3_lsf_stereo_reconstruct(
    int sfb_idx, int ms, int intensity_stereo,
    int short_block, int mixed_block,
    int intensity_scale, const int *right_scalefac,
    const int *intensity_pos_invalid, float *xr_l, float *xr_r)
{
    const uint16_t *long_bands = mpeg_layer3_sfb_long[sfb_idx];
    const uint16_t *short_bands = mpeg_layer3_sfb_short[sfb_idx];
    int long_band_count = short_block ? (mixed_block ? 6 : 0) : 22;
    int highest_nonzero_right_band = -1;

    for (int sfb = 0; sfb < long_band_count; ++sfb) {
        for (int i = long_bands[sfb]; i < long_bands[sfb + 1]; ++i) {
            if (xr_r[i] != 0.0f) {
                highest_nonzero_right_band = sfb;
                break;
            }
        }
    }

    for (int sfb = 0; sfb < long_band_count; ++sfb) {
        int start = long_bands[sfb];
        int end = long_bands[sfb + 1];
        int has_scalefactor = sfb < 21;
        int is_pos = has_scalefactor ? right_scalefac[sfb] : 0;
        int invalid = has_scalefactor ? intensity_pos_invalid[sfb] : 1;
        if (intensity_stereo && has_scalefactor &&
            sfb > highest_nonzero_right_band &&
            !invalid && is_pos <= 30) {
            mpeg_layer3_lsf_intensity_stereo_apply(
                xr_l, xr_r, start, end, is_pos, intensity_scale);
        } else if (ms) {
            mpeg_layer3_ms_stereo_apply(xr_l, xr_r, start, end);
        }
    }

    if (!short_block) return;

    int short_sfb_start = mixed_block ? 3 : 0;
    for (int window = 0; window < 3; ++window) {
        highest_nonzero_right_band = -1;
        for (int sfb = short_sfb_start; sfb < 13; ++sfb) {
            for (int line = short_bands[sfb];
                 line < short_bands[sfb + 1]; ++line) {
                int index = mpeg_layer3_short_sample_index(line, window);
                if (xr_r[index] != 0.0f) {
                    highest_nonzero_right_band = sfb;
                    break;
                }
            }
        }

        for (int sfb = short_sfb_start; sfb < 13; ++sfb) {
            int has_scalefactor = sfb < 12;
            int scale_index = 21 + sfb * 3 + window;
            int is_pos = has_scalefactor ? right_scalefac[scale_index] : 0;
            int invalid = has_scalefactor
                ? intensity_pos_invalid[scale_index] : 1;
            int start = short_bands[sfb];
            int end = short_bands[sfb + 1];
            int use_intensity = intensity_stereo &&
                has_scalefactor && sfb > highest_nonzero_right_band &&
                !invalid &&
                is_pos <= 30;
            float opposite = 1.0f;
            if (use_intensity && is_pos > 0) {
                int exponent = (is_pos + 1) / 2;
                opposite = powf(2.0f,
                    -(float)exponent *
                    (intensity_scale ? 0.5f : 0.25f));
            }

            for (int line = start; line < end; ++line) {
                int index = mpeg_layer3_short_sample_index(line, window);
                if (use_intensity) {
                    float left = xr_l[index];
                    if (is_pos == 0) {
                        xr_r[index] = left;
                    } else if (is_pos & 1) {
                        xr_l[index] = left * opposite;
                        xr_r[index] = left;
                    } else {
                        xr_r[index] = left * opposite;
                    }
                } else if (ms) {
                    mpeg_layer3_ms_stereo_apply(
                        xr_l, xr_r, index, index + 1);
                }
            }
        }
    }
}

/*
 * Main stereo reconstruction entry point for MPEG-1 and LSF blocks.
 */
static inline void mpeg_layer3_stereo_reconstruct(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    const mpeg_layer3_parsed_header    *hdr,
    const int                          *right_scalefac,
    const int                          *intensity_pos_invalid,
    float                              *xr_l,  /* in/out */
    float                              *xr_r)  /* in/out */
{
    if (hdr->n_channels < 2) return;

    int ms  = hdr->ms_stereo;
    int is  = hdr->intensity_stereo;
    if (!ms && !is) return;
    if (ms && !is) {
        mpeg_layer3_ms_stereo_apply(xr_l, xr_r, 0, 576);
        return;
    }

    int sfb_idx = mpeg_layer3_sfb_index(hdr->sample_rate);

    if (sfb_idx < 0) return;

    if (si->n_granules == 2) {
        const mpeg_layer3_granule_side_info *left = &si->gr[gr][0];
        const mpeg_layer3_granule_side_info *right = &si->gr[gr][1];
        if (left->block_type == 2 && right->block_type == 2 &&
            left->mixed_block == right->mixed_block) {
            mpeg_layer3_mpeg1_short_stereo_reconstruct(
                sfb_idx, ms, is, left->mixed_block, right_scalefac,
                xr_l, xr_r);
            return;
        }
        if (left->block_type != 2 && right->block_type != 2) {
            mpeg_layer3_mpeg1_long_stereo_reconstruct(
                sfb_idx, ms, is, right_scalefac, xr_l, xr_r);
            return;
        }
    }

    if (si->n_granules == 1) {
        const mpeg_layer3_granule_side_info *left = &si->gr[gr][0];
        const mpeg_layer3_granule_side_info *right = &si->gr[gr][1];
        if (left->block_type == right->block_type &&
            left->mixed_block == right->mixed_block) {
            mpeg_layer3_lsf_stereo_reconstruct(
                sfb_idx, ms, is, left->block_type == 2,
                left->block_type == 2 && left->mixed_block,
                right->scalefac_compress & 1, right_scalefac,
                intensity_pos_invalid, xr_l, xr_r);
            return;
        }
    }

    if (ms) {
        mpeg_layer3_ms_stereo_apply(xr_l, xr_r, 0, 576);
    }
}

#endif /* MPEG_LAYER3_STEREO_RECONSTRUCTION_H */
