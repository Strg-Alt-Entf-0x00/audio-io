/*
 * mpeg_layer3.h — internal C interface for the MP3 implementation
 *
 * This header is consumed by audio-io's implementation and is not installed
 * as part of the public package API.
 * No ID3/tag handling.  Pure elementary-stream frames only.
 * No global state — every function is reentrant.
 * Error reporting via return values (no errno-style globals).
 *
 * Usage pattern (encoder):
 *   mpeg_layer3_encoder_config cfg = { .sample_rate = 44100, .channels = 2,
 *       .rate_mode = MPEG_LAYER3_RATE_MODE_CBR, .bitrate_kbps = 192 };
 *   mpeg_layer3_encoder *enc = mpeg_layer3_encoder_create(&cfg);
 *   size_t written = mpeg_layer3_encoder_encode(enc, pcm, n, out, out_cap);
 *   written += mpeg_layer3_encoder_flush(enc, out + written, out_cap - written);
 *   mpeg_layer3_encoder_destroy(enc);
 *
 * Usage pattern (decoder):
 *   mpeg_layer3_decoder *dec = mpeg_layer3_decoder_create();
 *   size_t consumed;
 *   int channels, rate;
 *   int n = mpeg_layer3_decoder_decode(dec, data, len,
 *               &consumed, pcm_out, &channels, &rate);
 *   mpeg_layer3_decoder_destroy(dec);
 */

#ifndef MPEG_LAYER3_H
#define MPEG_LAYER3_H

#include <stddef.h>   /* size_t */
#include <stdint.h>   /* uint8_t, int16_t */

/* Encoder output alignment used by the internal gapless metadata writer. */
#define MPEG_LAYER3_ENCODER_OUTPUT_DELAY_SAMPLES 1057

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Opaque handles                                                       */
/* ------------------------------------------------------------------ */

typedef struct mpeg_layer3_encoder mpeg_layer3_encoder;
typedef struct mpeg_layer3_decoder mpeg_layer3_decoder;

/* ------------------------------------------------------------------ */
/* Enumerations                                                         */
/* ------------------------------------------------------------------ */

typedef enum {
    MPEG_LAYER3_RATE_MODE_CBR = 0,  /* constant bitrate                  */
    MPEG_LAYER3_RATE_MODE_ABR = 1,  /* average-rate budget, legal frame rates */
    MPEG_LAYER3_RATE_MODE_VBR = 2   /* quality-budget-driven variable rate */
} mpeg_layer3_rate_mode;

typedef enum {
    MPEG_LAYER3_CHANNEL_STEREO       = 0,  /* plain stereo                          */
    MPEG_LAYER3_CHANNEL_JOINT_STEREO = 1,  /* MS + Intensity, granule-fine decision */
    MPEG_LAYER3_CHANNEL_DUAL         = 2,  /* dual mono (two independent channels)  */
    MPEG_LAYER3_CHANNEL_MONO         = 3   /* single channel                        */
} mpeg_layer3_channel_mode;

typedef enum {
    MPEG_LAYER3_PCM_FORMAT_FLOAT32 = 0,  /* 32-bit float, range [-1.0, +1.0] */
    MPEG_LAYER3_PCM_FORMAT_INT16   = 1   /* signed 16-bit integer            */
} mpeg_layer3_pcm_format;

/* ------------------------------------------------------------------ */
/* Encoder configuration                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    /* Audio format */
    int sample_rate;    /* one of: 8000, 11025, 12000, 16000, 22050, 24000,
                           32000, 44100, 48000 Hz                           */
    int channels;       /* 1 (mono) or 2 (stereo)                           */

    /* Rate control */
    mpeg_layer3_rate_mode rate_mode;
    int bitrate_kbps;   /* CBR bitrate, ABR target, or VBR maximum */
                        /* ABR accepts any integer within the MPEG version's range. */
    int vbr_quality;    /* VBR bit-budget scale: 0 highest, 9 lowest */

    /* Channel mode. Joint Stereo currently applies MS to all subband slices. */
    mpeg_layer3_channel_mode channel_mode_hint;

    /* PCM input format */
    mpeg_layer3_pcm_format pcm_format;

    /* Optional features */
    int enable_crc;          /* 1 = embed CRC-16 in every frame header     */
    int enable_xing_header;  /* reserved; nonzero is rejected (unsupported) */
    int enable_gapless_info; /* reserved; nonzero is rejected (unsupported) */

    /* SIMD override: -1 = auto-detect, 0 = scalar, 1 = SSE2, 2 = AVX2+FMA */
    int simd_override;
} mpeg_layer3_encoder_config;

/* ------------------------------------------------------------------ */
/* Encoder API                                                         */
/* ------------------------------------------------------------------ */

/*
 * mpeg_layer3_encoder_create — allocate and initialise a new encoder.
 * Returns NULL on invalid configuration or allocation failure.
 */
mpeg_layer3_encoder *mpeg_layer3_encoder_create(
    const mpeg_layer3_encoder_config *cfg);

/*
 * mpeg_layer3_encoder_encode — encode interleaved PCM samples.
 *
 *   pcm       — interleaved float32 samples (L,R,L,R,...) or int16
 *               depending on cfg->pcm_format at create time.
 *   n_samples — number of *per-channel* samples (total buffer size =
 *               n_samples * channels).
 *   out       — output buffer for MP3 frame bytes.
 *   out_cap   — capacity of output buffer in bytes.
 *
 * Returns the number of MP3 bytes written into `out`.
 * Returns (size_t)-1 on error (out_cap too small, null pointer, etc.).
 *
 * The encoder buffers input internally; output may lag behind input
 * by up to one frame (1152 samples at 44.1 kHz).
 */
size_t mpeg_layer3_encoder_encode(
    mpeg_layer3_encoder *enc,
    const float         *pcm,
    size_t               n_samples,
    uint8_t             *out,
    size_t               out_cap);

/*
 * mpeg_layer3_encoder_encode_int16 — same as above but for int16 PCM.
 */
size_t mpeg_layer3_encoder_encode_int16(
    mpeg_layer3_encoder *enc,
    const int16_t       *pcm,
    size_t               n_samples,
    uint8_t             *out,
    size_t               out_cap);

/*
 * mpeg_layer3_encoder_flush — drain any remaining buffered samples and add
 * zero-padded frames as needed to cover the encoder output delay. Without
 * Xing/gapless metadata, the decoded stream may still include delay and
 * padding around the source samples.
 *
 * Returns (size_t)-1 if the output buffer is too small or encoding fails.
 *
 * Call once at end of stream.
 * Returns bytes written, or (size_t)-1 on error.
 */
size_t mpeg_layer3_encoder_flush(
    mpeg_layer3_encoder *enc,
    uint8_t             *out,
    size_t               out_cap);

/*
 * mpeg_layer3_encoder_destroy — free all resources.
 * Safe to call with NULL.
 */
void mpeg_layer3_encoder_destroy(mpeg_layer3_encoder *enc);

/* ------------------------------------------------------------------ */
/* Decoder API                                                         */
/* ------------------------------------------------------------------ */

/*
 * mpeg_layer3_decoder_create — allocate and initialise a new decoder.
 * The decoder is format-agnostic; it auto-detects MPEG version and
 * sample rate from the stream header.
 * Returns NULL on allocation failure.
 */
mpeg_layer3_decoder *mpeg_layer3_decoder_create(void);

/*
 * mpeg_layer3_decoder_decode — feed raw bytes and receive PCM.
 *
 *   data        — pointer to input bytes (may contain partial frames,
 *                 multiple frames, or garbage before first sync word).
 *   len         — number of bytes available at `data`.
 *   consumed    — [out] number of input bytes consumed.
 *   pcm_out     — [out] output PCM buffer (float32, interleaved L,R).
 *                 Must be at least 2304 floats (2 granules × 576 × 2 ch).
 *   out_channels— [out] number of output channels (1 or 2).
 *   out_rate    — [out] output sample rate in Hz.
 *
 * Returns the number of *per-channel* PCM samples written (0 if no
 * complete frame was decoded yet), or a negative error code:
 *   MPEG_LAYER3_ERR_SYNC_LOST  — no sync word found in `data`.
 *   MPEG_LAYER3_ERR_CORRUPT    — frame header or CRC invalid.
 *   MPEG_LAYER3_ERR_NULL_PTR   — null argument.
 */
int mpeg_layer3_decoder_decode(
    mpeg_layer3_decoder *dec,
    const uint8_t       *data,
    size_t               len,
    size_t              *consumed,
    float               *pcm_out,
    int                 *out_channels,
    int                 *out_rate);

/*
 * mpeg_layer3_decoder_decode_int16 — same as above, output as int16.
 */
int mpeg_layer3_decoder_decode_int16(
    mpeg_layer3_decoder *dec,
    const uint8_t       *data,
    size_t               len,
    size_t              *consumed,
    int16_t             *pcm_out,
    int                 *out_channels,
    int                 *out_rate);

/*
 * mpeg_layer3_decoder_reset — flush internal state (bit reservoir,
 * overlap buffers) without deallocating.  Use when seeking or after
 * a stream discontinuity.
 */
void mpeg_layer3_decoder_reset(mpeg_layer3_decoder *dec);

/*
 * mpeg_layer3_decoder_destroy — free all resources.
 * Safe to call with NULL.
 */
void mpeg_layer3_decoder_destroy(mpeg_layer3_decoder *dec);

/* ------------------------------------------------------------------ */
/* Error codes                                                         */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_OK            (0)
#define MPEG_LAYER3_ERR_SYNC_LOST (-1)
#define MPEG_LAYER3_ERR_CORRUPT   (-2)
#define MPEG_LAYER3_ERR_NULL_PTR  (-3)
#define MPEG_LAYER3_ERR_NO_MEM    (-4)
#define MPEG_LAYER3_ERR_CONFIG    (-5)
#define MPEG_LAYER3_ERR_OVERFLOW  (-6)

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MPEG_LAYER3_H */
