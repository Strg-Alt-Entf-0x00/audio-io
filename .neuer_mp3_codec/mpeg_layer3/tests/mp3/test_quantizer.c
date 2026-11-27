#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/mp3/encoder/mpeg_layer3_quantizer.h"
#include "../../src/mp3/encoder/mpeg_layer3_encoder.h"
#include "../../src/mp3/encoder/mpeg_layer3_bitstream_writer.h"
#include "../../src/mp3/decoder/mpeg_layer3_requantizer.h"
#include "../../src/mp3/decoder/mpeg_layer3_scalefactor_decoder.h"

static int test_gain_tracks_signal_magnitude(void) {
    float xr[576];
    float xmin[39];
    int out_ix[576];
    int out_scalefac[57];
    int gain = 0, bits = 0, big_values = 0, scalefac_scale = 0;
    int table_select[3];
    int region0 = 0, region1 = 0, count1 = 0;

    memset(xr, 0, sizeof(xr));
    memset(xmin, 0, sizeof(xmin));
    for (int i = 0; i < 576; ++i)
        xr[i] = 100.0f;
    mpeg_layer3_quantize_outer_loop(
        xr, xmin, 44100, 4096,
        MPEG_LAYER3_BLOCK_LONG,
        out_ix, out_scalefac,
        &gain, &bits, &big_values, table_select,
        &region0, &region1, &count1, &scalefac_scale);

    int max_q = 0;
    for (int i = 0; i < 576; ++i) {
        int v = abs(out_ix[i]);
        if (v > max_q) max_q = v;
    }

    if (max_q == 0) {
        fprintf(stderr, "large coefficient magnitude quantized to zero: gain=%d max_q=%d\n",
                gain, max_q);
        return 1;
    }
    if (max_q > 8191) {
        fprintf(stderr, "quantized coefficients exceeded ISO magnitude: gain=%d max_q=%d\n",
                gain, max_q);
        return 1;
    }
    if (gain < 210) {
        fprintf(stderr, "gain was attenuated by an implicit analysis scale: gain=%d max_q=%d\n",
                gain, max_q);
        return 1;
    }
    return 0;
}

static int test_encoder_decoder_gain_contract(void) {
    const float values[] = { -0.125f, 0.75f, 3.5f, 12.0f };
    const int gains[] = { 180, 210, 230 };
    const int scalefactors[] = { 0, 3, 15 };
    const int scales[] = { 0, 1 };

    for (size_t value_index = 0; value_index < sizeof(values) / sizeof(values[0]); ++value_index) {
        for (size_t gain_index = 0; gain_index < sizeof(gains) / sizeof(gains[0]); ++gain_index) {
            for (size_t sf_index = 0; sf_index < sizeof(scalefactors) / sizeof(scalefactors[0]); ++sf_index) {
                for (size_t scale_index = 0; scale_index < sizeof(scales) / sizeof(scales[0]); ++scale_index) {
                    int ix[1];
                    float reconstructed[1] = {0.0f};
                    float global_factor = powf(2.0f,
                        (float)(gains[gain_index] - 210) / 4.0f);
                    float sf_factor = powf(2.0f,
                        -0.5f * (float)(scales[scale_index] ? 2 : 1) *
                        (float)scalefactors[sf_index]);
                    float expected_factor = global_factor * sf_factor;
                    float expected;

                    ix[0] = mpeg_layer3_quantize_one(
                        values[value_index], gains[gain_index] - 210,
                        scalefactors[sf_index], scales[scale_index]);
                    mpeg_layer3_requantize_long_band(
                        ix, reconstructed, 0, 1, global_factor,
                        scalefactors[sf_index], 0,
                        scales[scale_index] ? 2 : 1);
                    expected = (ix[0] < 0 ? -1.0f : 1.0f) *
                        powf((float)(ix[0] < 0 ? -ix[0] : ix[0]), 4.0f / 3.0f) *
                        expected_factor;
                    if (fabsf(reconstructed[0] - expected) > 1.0e-6f) {
                        fprintf(stderr,
                            "encoder/decoder gain contract mismatch: gain=%d sf=%d scale=%d ix=%d\n",
                            gains[gain_index], scalefactors[sf_index],
                            scales[scale_index], ix[0]);
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

static int test_long_blocks_allow_nonzero_scalefactors(void) {
    float xr[576];
    float xmin[39];
    int out_ix[576];
    int out_scalefac[57];
    int gain = 0, bits = 0, big_values = 0, scalefac_scale = 0;
    int table_select[3];
    int region0 = 0, region1 = 0, count1 = 0;

    memset(xr, 0, sizeof(xr));
    memset(xmin, 0, sizeof(xmin));
    for (int i = 0; i < 576; ++i)
        xr[i] = 10.0f + 0.5f * (float)(i % 14);

    mpeg_layer3_quantize_outer_loop(
        xr, xmin, 16000, 4096,
        MPEG_LAYER3_BLOCK_LONG,
        out_ix, out_scalefac,
        &gain, &bits, &big_values, table_select,
        &region0, &region1, &count1, &scalefac_scale);

    int has_nonzero_ix = 0;
    int has_nonzero_sf = 0;
    for (int i = 0; i < 576; ++i) {
        if (out_ix[i] != 0) {
            has_nonzero_ix = 1;
            break;
        }
    }
    for (int i = 0; i < 21; ++i) {
        if (out_scalefac[i] != 0) {
            has_nonzero_sf = 1;
            break;
        }
    }

    if (!has_nonzero_ix || !has_nonzero_sf) {
        fprintf(stderr, "long-block quantization discarded active signal or scalefactor bands\n");
        return 1;
    }
    return 0;
}

static int test_mpeg2_short_block_scalefactors_are_written(void) {
    uint8_t output[128] = {0};
    mpeg_layer3_bit_writer w;
    mpeg_layer3_bit_writer_init(&w, output, sizeof(output));

    int scalefac[57] = {0};
    for (int i = 0; i < 21; ++i)
        scalefac[i] = (i % 3) + 1;
    int compress = mpeg_layer3_mpeg2_choose_scalefac_compress(scalefac);
    if (compress <= 0) {
        fprintf(stderr, "MPEG-2 chooser did not produce a nonzero scalefactor compression value\n");
        return 1;
    }

    mpeg_layer3_write_scalefactors_mpeg2_short(&w, compress, scalefac, 0);

    if (mpeg_layer3_bit_writer_pos(&w) == 0) {
        fprintf(stderr, "MPEG-2 short-block scalefactors were not emitted\n");
        return 1;
    }
    return 0;
}

static int test_mpeg2_long_partition_matches_decoder(void) {
    for (int i = 0; i < 28; ++i) {
        if (mpeg_layer3_mpeg2_scf_partition_long[i] !=
            mpeg_layer3_mpeg2_scf_partitions[0][i]) {
            fprintf(stderr,
                    "MPEG-2 long partition mismatch at index %d: writer=%d decoder=%d\n",
                    i,
                    mpeg_layer3_mpeg2_scf_partition_long[i],
                    mpeg_layer3_mpeg2_scf_partitions[0][i]);
            return 1;
        }
    }
    return 0;
}

static int test_quantize_one_uses_full_scalefactor_step(void) {
    float xr = 1.0f;
    int q = mpeg_layer3_quantize_one(xr, 0, 3, 0);
        int expected = (int)(powf(powf(2.0f, 1.5f), 0.75f) + 0.36f);

    if (q != expected) {
        fprintf(stderr, "quantizer exponent mismatch: q=%d expected=%d for xr=1, gain=210, sf=3\n",
                q, expected);
        return 1;
    }
    return 0;
}

static int test_short_blocks_choose_scalefactors(void) {
    float xr[576];
    float xmin[39];
    int out_ix[576];
    int out_scalefac[57];
    int gain = 0, bits = 0, big_values = 0, scalefac_scale = 0;
    int table_select[3];
    int region0 = 0, region1 = 0, count1 = 0;

    memset(xr, 0, sizeof(xr));
    memset(xmin, 0, sizeof(xmin));
    for (int i = 0; i < 576; ++i)
        xr[i] = 8.0f + 0.25f * (float)(i % 17);

    mpeg_layer3_quantize_outer_loop(
        xr, xmin, 16000, 4096,
        MPEG_LAYER3_BLOCK_SHORT,
        out_ix, out_scalefac,
        &gain, &bits, &big_values, table_select,
        &region0, &region1, &count1, &scalefac_scale);

    for (int i = 21; i < 57; ++i) {
        if (out_scalefac[i] != 0)
            return 0;
    }
    fprintf(stderr, "short-block quantization left all short scalefactors at zero\n");
    return 1;
}

static int test_encoder_uses_transient_block_type(void) {
    mpeg_layer3_encoder_config cfg = {0};
    cfg.sample_rate = 16000;
    cfg.channels = 1;
    cfg.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    cfg.bitrate_kbps = 128;
    cfg.channel_mode_hint = MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    cfg.pcm_format = MPEG_LAYER3_PCM_FORMAT_INT16;

    mpeg_layer3_encoder *enc = mpeg_layer3_encoder_create(&cfg);
    if (!enc) {
        fprintf(stderr, "encoder_create failed during transient block regression\n");
        return 1;
    }

    float pcm[576];
    for (int i = 0; i < 576; ++i)
        pcm[i] = 0.02f * sinf((float)i * 0.3f);
    for (int i = 72 * 4; i < 72 * 5; ++i)
        pcm[i] = 0.8f;
    for (int i = 0; i < 8; ++i)
        enc->transient_prev_energy[0][i] = 0.1f;

    uint8_t out[4096] = {0};
    size_t written = mpeg_layer3_encoder_encode(enc, pcm, 576, out, sizeof(out));
    if (written == (size_t)-1) {
        fprintf(stderr, "encoder_encode failed during transient block regression\n");
        mpeg_layer3_encoder_destroy(enc);
        return 1;
    }

    int used_short = enc->block_type[0][0] == MPEG_LAYER3_BLOCK_SHORT ||
                     enc->block_type[0][0] == MPEG_LAYER3_BLOCK_START;
    mpeg_layer3_encoder_destroy(enc);
    if (!used_short) {
        fprintf(stderr, "encoder ignored transient detector and forced long-block mode\n");
        return 1;
    }
    return 0;
}

static int test_mpeg2_scalefactor_compress_represents_active_bands(void) {
    int scalefac[57] = {0};
    for (int sfb = 0; sfb < 21; ++sfb)
        scalefac[sfb] = (sfb % 5) + 1;

    int compress = mpeg_layer3_mpeg2_choose_scalefac_compress(scalefac);
    if (compress == 0) {
        fprintf(stderr,
                "MPEG-2 scalefactor chooser returned zero for active bands\n");
        return 1;
    }
    return 0;
}


static int test_mpeg2_short_scalefactor_compress_is_not_zero(void) {
    int scalefac[57] = {0};
    for (int i = 21; i < 57; ++i)
        scalefac[i] = (i % 4) + 1;
    if (mpeg_layer3_mpeg2_choose_short_scalefac_compress(scalefac) == 0) {
        fprintf(stderr, "MPEG-2 short scalefactors were assigned zero slen\n");
        return 1;
    }
    return 0;
}

static int test_mpeg2_short_scalefactor_compress_represents_scaled_values(void) {
    int scalefac[57] = {0};
    for (int i = 21; i < 57; ++i)
        scalefac[i] = 8;
    if (mpeg_layer3_mpeg2_choose_short_scalefac_compress(scalefac) == 0) {
        fprintf(stderr, "MPEG-2 short compression cannot represent scaled value 8\n");
        return 1;
    }
    return 0;
}

int main(void) {
    if (test_gain_tracks_signal_magnitude() != 0)
        return 1;
    if (test_long_blocks_allow_nonzero_scalefactors() != 0)
        return 1;
    if (test_mpeg2_short_block_scalefactors_are_written() != 0)
        return 1;
    if (test_mpeg2_long_partition_matches_decoder() != 0)
        return 1;
    if (test_quantize_one_uses_full_scalefactor_step() != 0)
        return 1;
    if (test_short_blocks_choose_scalefactors() != 0)
        return 1;
    if (test_encoder_uses_transient_block_type() != 0)
        return 1;
    if (test_mpeg2_scalefactor_compress_represents_active_bands() != 0)
        return 1;
    if (test_mpeg2_short_scalefactor_compress_is_not_zero() != 0)
        return 1;
    if (test_mpeg2_short_scalefactor_compress_represents_scaled_values() != 0)
        return 1;
    puts("quantizer_gain_adapts");
    return 0;
}
