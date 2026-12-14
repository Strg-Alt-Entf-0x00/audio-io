#include <cstddef>
#include <cstdint>

#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif

namespace audio_io {
namespace resampler {

void resampler_process_mono_neon(
    const float* __restrict padded_input,
    const float* __restrict poly_table,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept
{
    if (out_frames == 0) return;

    const uint64_t uL = static_cast<uint64_t>(L);
    const uint64_t uM = static_cast<uint64_t>(M);
    const uint64_t q0 = start_out_frame / uL;
    const uint64_t r0 = start_out_frame % uL;
    const uint64_t rM = r0 * uM;
    const uint64_t center = q0 * uM + rM / uL;
    int phase = static_cast<int>(rM % uL);

    const uint64_t step_int = uM / uL;
    const int step_rem = static_cast<int>(uM % uL);

    size_t n_in = static_cast<size_t>(center - physical_origin);

    for (size_t i = 0; i < out_frames; ++i) {
        const float* __restrict in = padded_input + n_in;
        const float* __restrict f = poly_table + static_cast<size_t>(phase) * 64;

        float32x4_t s0 = vmulq_f32(vld1q_f32(in +  0), vld1q_f32(f +  0));
        float32x4_t s1 = vmulq_f32(vld1q_f32(in +  4), vld1q_f32(f +  4));
        float32x4_t s2 = vmulq_f32(vld1q_f32(in +  8), vld1q_f32(f +  8));
        float32x4_t s3 = vmulq_f32(vld1q_f32(in + 12), vld1q_f32(f + 12));

        s0 = vfmaq_f32(s0, vld1q_f32(in + 16), vld1q_f32(f + 16));
        s1 = vfmaq_f32(s1, vld1q_f32(in + 20), vld1q_f32(f + 20));
        s2 = vfmaq_f32(s2, vld1q_f32(in + 24), vld1q_f32(f + 24));
        s3 = vfmaq_f32(s3, vld1q_f32(in + 28), vld1q_f32(f + 28));

        s0 = vfmaq_f32(s0, vld1q_f32(in + 32), vld1q_f32(f + 32));
        s1 = vfmaq_f32(s1, vld1q_f32(in + 36), vld1q_f32(f + 36));
        s2 = vfmaq_f32(s2, vld1q_f32(in + 40), vld1q_f32(f + 40));
        s3 = vfmaq_f32(s3, vld1q_f32(in + 44), vld1q_f32(f + 44));

        s0 = vfmaq_f32(s0, vld1q_f32(in + 48), vld1q_f32(f + 48));
        s1 = vfmaq_f32(s1, vld1q_f32(in + 52), vld1q_f32(f + 52));
        s2 = vfmaq_f32(s2, vld1q_f32(in + 56), vld1q_f32(f + 56));
        s3 = vfmaq_f32(s3, vld1q_f32(in + 60), vld1q_f32(f + 60));

        const float32x4_t sum = vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3));
        output[i] = vaddvq_f32(sum);

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

void resampler_process_stereo_neon(
    const float* __restrict padded_interleaved,
    const float* __restrict poly_table_stereo,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept
{
    if (out_frames == 0) return;

    const uint64_t uL = static_cast<uint64_t>(L);
    const uint64_t uM = static_cast<uint64_t>(M);
    const uint64_t q0 = start_out_frame / uL;
    const uint64_t r0 = start_out_frame % uL;
    const uint64_t rM = r0 * uM;
    const uint64_t center = q0 * uM + rM / uL;
    int phase = static_cast<int>(rM % uL);

    const uint64_t step_int = uM / uL;
    const int step_rem = static_cast<int>(uM % uL);

    size_t n_in = static_cast<size_t>(center - physical_origin);

    for (size_t i = 0; i < out_frames; ++i) {
        const float* __restrict in = padded_interleaved + n_in * 2;
        const float* __restrict fs = poly_table_stereo + static_cast<size_t>(phase) * 128;

        float32x4_t s0 = vmulq_f32(vld1q_f32(in +   0), vld1q_f32(fs +   0));
        float32x4_t s1 = vmulq_f32(vld1q_f32(in +   4), vld1q_f32(fs +   4));
        float32x4_t s2 = vmulq_f32(vld1q_f32(in +   8), vld1q_f32(fs +   8));
        float32x4_t s3 = vmulq_f32(vld1q_f32(in +  12), vld1q_f32(fs +  12));

        for (int off = 16; off < 128; off += 16) {
            s0 = vfmaq_f32(s0, vld1q_f32(in + off +  0), vld1q_f32(fs + off +  0));
            s1 = vfmaq_f32(s1, vld1q_f32(in + off +  4), vld1q_f32(fs + off +  4));
            s2 = vfmaq_f32(s2, vld1q_f32(in + off +  8), vld1q_f32(fs + off +  8));
            s3 = vfmaq_f32(s3, vld1q_f32(in + off + 12), vld1q_f32(fs + off + 12));
        }

        const float32x4_t sum = vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3));
        const float32x2_t pair = vadd_f32(vget_low_f32(sum), vget_high_f32(sum));
        vst1_f32(output + i * 2, pair);

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

void resampler_process_multi_neon(
    const float* __restrict padded_interleaved,
    const float* __restrict poly_table,
    size_t out_frames,
    size_t channel_count,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept
{
    if (out_frames == 0) return;

    const uint64_t uL = static_cast<uint64_t>(L);
    const uint64_t uM = static_cast<uint64_t>(M);
    const uint64_t q0 = start_out_frame / uL;
    const uint64_t r0 = start_out_frame % uL;
    const uint64_t rM = r0 * uM;
    const uint64_t center = q0 * uM + rM / uL;
    int phase = static_cast<int>(rM % uL);

    const uint64_t step_int = uM / uL;
    const int step_rem = static_cast<int>(uM % uL);

    size_t n_in = static_cast<size_t>(center - physical_origin);

    if (channel_count == 6) {
        // Fast path for 5.1 surround (6 interleaved channels)
        for (size_t i = 0; i < out_frames; ++i) {
            const float* __restrict in_base = padded_interleaved + n_in * 6;
            const float* __restrict f = poly_table + static_cast<size_t>(phase) * 64;
            float* __restrict out = output + i * 6;

            float32x4_t acc_lo0 = vdupq_n_f32(0.0f);
            float32x4_t acc_lo1 = vdupq_n_f32(0.0f);
            float32x2_t acc_hi0 = vdup_n_f32(0.0f);
            float32x2_t acc_hi1 = vdup_n_f32(0.0f);
            for (int k = 0; k < 64; k += 2) {
                const float32x4_t fk0 = vdupq_n_f32(f[k]);
                const float32x4_t fk1 = vdupq_n_f32(f[k + 1]);
                const float* __restrict p0 = in_base + k * 6;
                const float* __restrict p1 = p0 + 6;
                acc_lo0 = vfmaq_f32(acc_lo0, vld1q_f32(p0), fk0);
                acc_hi0 = vfma_f32(acc_hi0, vld1_f32(p0 + 4), vget_low_f32(fk0));
                acc_lo1 = vfmaq_f32(acc_lo1, vld1q_f32(p1), fk1);
                acc_hi1 = vfma_f32(acc_hi1, vld1_f32(p1 + 4), vget_low_f32(fk1));
            }
            vst1q_f32(out, vaddq_f32(acc_lo0, acc_lo1));
            vst1_f32(out + 4, vadd_f32(acc_hi0, acc_hi1));

            n_in += static_cast<size_t>(step_int);
            phase += step_rem;
            if (phase >= L) {
                phase -= L;
                ++n_in;
            }
        }
        return;
    }

    if (channel_count == 8) {
        // Fast path for 7.1 surround (8 interleaved channels)
        for (size_t i = 0; i < out_frames; ++i) {
            const float* __restrict in_base = padded_interleaved + n_in * 8;
            const float* __restrict f = poly_table + static_cast<size_t>(phase) * 64;
            float* __restrict out = output + i * 8;

            float32x4_t acc_lo = vdupq_n_f32(0.0f);
            float32x4_t acc_hi = vdupq_n_f32(0.0f);
            for (int k = 0; k < 64; ++k) {
                const float32x4_t fk = vdupq_n_f32(f[k]);
                const float* __restrict p = in_base + k * 8;
                acc_lo = vfmaq_f32(acc_lo, vld1q_f32(p), fk);
                acc_hi = vfmaq_f32(acc_hi, vld1q_f32(p + 4), fk);
            }
            vst1q_f32(out, acc_lo);
            vst1q_f32(out + 4, acc_hi);

            n_in += static_cast<size_t>(step_int);
            phase += step_rem;
            if (phase >= L) {
                phase -= L;
                ++n_in;
            }
        }
        return;
    }

    for (size_t i = 0; i < out_frames; ++i) {
        const float* __restrict in_base = padded_interleaved + n_in * channel_count;
        const float* __restrict f = poly_table + static_cast<size_t>(phase) * 64;
        float* __restrict out = output + i * channel_count;

        for (size_t ch = 0; ch < channel_count; ++ch) {
            out[ch] = 0.0f;
        }
        for (int k = 0; k < 64; ++k) {
            const float fk = f[k];
            const float* __restrict frame_in = in_base + static_cast<size_t>(k) * channel_count;
            size_t ch = 0;
            if (channel_count >= 4) {
                const float32x4_t vfk = vdupq_n_f32(fk);
                for (; ch + 3 < channel_count; ch += 4) {
                    float32x4_t acc = vld1q_f32(out + ch);
                    acc = vfmaq_f32(acc, vld1q_f32(frame_in + ch), vfk);
                    vst1q_f32(out + ch, acc);
                }
            }
            for (; ch < channel_count; ++ch) {
                out[ch] += frame_in[ch] * fk;
            }
        }

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

} // namespace resampler
} // namespace audio_io
