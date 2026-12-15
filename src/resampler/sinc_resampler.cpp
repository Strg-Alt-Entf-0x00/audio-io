// sinc_resampler.cpp - High-quality Windowed-Sinc audio resampler (internal)
// Part of audio-io-1.0.0
//
// Algorithm details:
//   1. Compute GCD-reduced rational ratio L/M (dst_rate/L = src_rate/M).
//   2. Build a Kaiser-windowed Sinc filter (beta=10.0, ~100dB stopband
//      attenuation, unity DC-normalized per phase) at the Nyquist of the
//      lower rate.
//   3. Contiguous 32-byte-aligned polyphase table shared via cache, with
//      incremental phase stepping (zero integer division in inner loop) and
//      4-accumulator SIMD (AVX2) / unrolled scalar kernels for both batch
//      and streaming resampling.

#include "sinc_resampler.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <numeric>
#include <stdexcept>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace audio_io {
namespace resampler {

constexpr int NUM_TAPS = 64;
constexpr int HALF_TAPS = 32;
constexpr int MAX_POLYPHASE_PHASES = 4096;

namespace detail {

struct PolyphaseTable {
    int phases = 0;
    float* data = nullptr;
    float* data_stereo = nullptr;

    explicit PolyphaseTable(int num_phases) : phases(num_phases) {
        if (num_phases > 0) {
            const size_t count = static_cast<size_t>(num_phases) * NUM_TAPS;
            data = static_cast<float*>(
                ::operator new(count * sizeof(float), std::align_val_t{32}));
            std::memset(data, 0, count * sizeof(float));
            data_stereo = static_cast<float*>(
                ::operator new(count * 2 * sizeof(float), std::align_val_t{32}));
            std::memset(data_stereo, 0, count * 2 * sizeof(float));
        }
    }

    ~PolyphaseTable() {
        if (data != nullptr) {
            ::operator delete(data, std::align_val_t{32});
        }
        if (data_stereo != nullptr) {
            ::operator delete(data_stereo, std::align_val_t{32});
        }
    }

    PolyphaseTable(const PolyphaseTable&) = delete;
    PolyphaseTable& operator=(const PolyphaseTable&) = delete;
};

} // namespace detail

// ============================================================================
// Math helpers
// ============================================================================

static double bessel_i0(double x) {
    double sum  = 1.0;
    double term = 1.0;
    double half = x * 0.5;
    for (int k = 1; k <= 32; ++k) {
        term *= (half / k) * (half / k);
        sum  += term;
        if (term < sum * 1e-15) break;
    }
    return sum;
}

static double sinc(double x) {
    if (std::fabs(x) < 1e-12) return 1.0;
    const double px = M_PI * x;
    return std::sin(px) / px;
}

// ============================================================================
// Filter construction
// ============================================================================

static std::vector<double> build_kaiser_sinc(int half_length, double cutoff_norm, double beta) {
    const int length = 2 * half_length + 1;
    const double i0_beta = bessel_i0(beta);
    const double inv_half = 1.0 / static_cast<double>(half_length);

    std::vector<double> h(static_cast<size_t>(length));
    for (int n = 0; n < length; ++n) {
        const double x = static_cast<double>(n - half_length);
        const double xn = x * inv_half;
        const double r = 1.0 - xn * xn;
        const double w = bessel_i0(beta * std::sqrt(std::max(0.0, r))) / i0_beta;
        h[static_cast<size_t>(n)] = w * 2.0 * cutoff_norm * sinc(2.0 * cutoff_norm * x);
    }
    return h;
}

// ============================================================================
// CPU feature detection (x86/x64 AVX2)
// ============================================================================

#if defined(_MSC_VER) || defined(__GNUC__)
  #if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
    #ifdef _MSC_VER
      #include <intrin.h>
    #else
      #include <cpuid.h>
    #endif
    #define HAS_X86_SIMD 1
  #endif
#endif

#if defined(AUDIO_IO_HAS_AVX2) && defined(HAS_X86_SIMD)
static uint64_t read_xcr0() {
  #ifdef _MSC_VER
    return _xgetbv(0);
  #else
    uint32_t eax, edx;
    __asm__ volatile ("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return (static_cast<uint64_t>(edx) << 32) | eax;
  #endif
}
#endif

static bool has_avx2() {
#if defined(AUDIO_IO_HAS_AVX2) && defined(HAS_X86_SIMD)
  #ifdef _MSC_VER
    int cpuInfo[4];
    __cpuid(cpuInfo, 0);
    if (cpuInfo[0] < 7) return false;
    __cpuid(cpuInfo, 1);
    const bool hasFma = (cpuInfo[2] & (1 << 12)) != 0;
    if ((cpuInfo[2] & (1 << 27)) && (cpuInfo[2] & (1 << 28)) &&
        hasFma &&
        (read_xcr0() & 0x6) == 0x6) {
        __cpuidex(cpuInfo, 7, 0);
        return (cpuInfo[1] & (1 << 5)) != 0;
    }
  #else
    unsigned int eax, ebx, ecx, edx;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
#if defined(AUDIO_IO_HAS_AVX2_FMA)
        const bool fmaOk = (ecx & (1u << 12)) != 0;
#else
        const bool fmaOk = true;
#endif
        if ((ecx & bit_AVX) && (ecx & bit_OSXSAVE) && fmaOk &&
            (read_xcr0() & 0x6) == 0x6) {
            if (__get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx)) {
                return (ebx & bit_AVX2) != 0;
            }
        }
    }
  #endif
#endif
    return false;
}

#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
  #if defined(_MSC_VER) && !defined(__clang__)
    #include <arm64_neon.h>
  #else
    #include <arm_neon.h>
  #endif
#endif

static bool has_neon() {
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    return true;
#else
    return false;
#endif
}

#if defined(AUDIO_IO_HAS_AVX2)
void resampler_process_mono_avx2(
    const float* __restrict padded_input,
    const float* __restrict poly_table,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept;

void resampler_process_stereo_avx2(
    const float* __restrict padded_interleaved,
    const float* __restrict poly_table,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept;
#endif

#if defined(AUDIO_IO_HAS_NEON)
void resampler_process_mono_neon(
    const float* __restrict padded_input,
    const float* __restrict poly_table,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept;

void resampler_process_stereo_neon(
    const float* __restrict padded_interleaved,
    const float* __restrict poly_table_stereo,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept;

void resampler_process_multi_neon(
    const float* __restrict padded_interleaved,
    const float* __restrict poly_table,
    size_t out_frames,
    size_t channel_count,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept;
#endif

// ============================================================================
// Shared Polyphase Filter Cache
// ============================================================================

struct FilterCacheKey {
    int L, M;
    bool operator<(const FilterCacheKey& other) const {
        if (L != other.L) return L < other.L;
        return M < other.M;
    }
};

static std::mutex g_filterCacheMutex;
static std::map<FilterCacheKey, std::shared_ptr<const detail::PolyphaseTable>> g_filterCache;

static std::shared_ptr<const detail::PolyphaseTable> build_polyphase_table(int L, int M) {
    auto table = std::make_shared<detail::PolyphaseTable>(L);
    if (L == 1 && M == 1) {
        table->data[31] = 1.0f;
        table->data_stereo[62] = 1.0f;
        table->data_stereo[63] = 1.0f;
        return table;
    }

    // Kaiser beta = 10.0 (~100 dB stopband attenuation) with cutoff slightly
    // inside Nyquist so the stopband edge sits right at Nyquist (eliminating
    // aliasing while preserving passband flatness up to ~0.90*Nyquist).
    constexpr double kBeta = 10.0;
    const double cutoff_norm = 0.460 / static_cast<double>(std::max(L, M));
    const int half_len = HALF_TAPS * L;
    const auto h_proto = build_kaiser_sinc(half_len, cutoff_norm, kBeta);
    const int proto_size = static_cast<int>(h_proto.size());

    for (int phase = 0; phase < L; ++phase) {
        float* row = table->data + static_cast<size_t>(phase) * NUM_TAPS;
        float* row_st = table->data_stereo + static_cast<size_t>(phase) * (NUM_TAPS * 2);
        double sum = 0.0;
        double temp[NUM_TAPS]{};
        for (int k = 0; k < NUM_TAPS; ++k) {
            const int old_k = k - 31; // [-31, 32]
            const int h_idx = half_len - old_k * L + phase;
            if (h_idx >= 0 && h_idx < proto_size) {
                const double val = h_proto[static_cast<size_t>(h_idx)] * L;
                temp[k] = val;
                sum += val;
            }
        }
        // Normalize each phase to exact unity DC gain (zero passband ripple).
        const double inv_sum = (std::fabs(sum) > 1e-12) ? (1.0 / sum) : 1.0;
        for (int k = 0; k < NUM_TAPS; ++k) {
            const float w = static_cast<float>(temp[k] * inv_sum);
            row[k] = w;
            row_st[2 * k + 0] = w;
            row_st[2 * k + 1] = w;
        }
    }
    return table;
}

static std::shared_ptr<const detail::PolyphaseTable> get_polyphase_table(int L, int M) {
    std::lock_guard<std::mutex> lock(g_filterCacheMutex);
    const FilterCacheKey key{L, M};
    auto it = g_filterCache.find(key);
    if (it != g_filterCache.end()) return it->second;

    auto table = build_polyphase_table(L, M);
    g_filterCache.emplace(key, table);
    return table;
}

// ============================================================================
// Portable Scalar Kernels (4-accumulator unrolled, incremental phase)
// ============================================================================

static void resampler_process_mono_scalar(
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
        const float* __restrict f = poly_table + static_cast<size_t>(phase) * NUM_TAPS;

        float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f;
        for (int k = 0; k < NUM_TAPS; k += 4) {
            s0 += in[k + 0] * f[k + 0];
            s1 += in[k + 1] * f[k + 1];
            s2 += in[k + 2] * f[k + 2];
            s3 += in[k + 3] * f[k + 3];
        }
        output[i] = (s0 + s1) + (s2 + s3);

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

static void resampler_process_stereo_scalar(
    const float* __restrict padded_interleaved,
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
        const float* __restrict in = padded_interleaved + n_in * 2;
        const float* __restrict f = poly_table + static_cast<size_t>(phase) * NUM_TAPS;

        float l0 = 0.0f, l1 = 0.0f, r0a = 0.0f, r1a = 0.0f;
        for (int k = 0; k < NUM_TAPS; k += 2) {
            const float fk0 = f[k];
            const float fk1 = f[k + 1];
            l0  += in[2 * k + 0] * fk0;
            r0a += in[2 * k + 1] * fk0;
            l1  += in[2 * k + 2] * fk1;
            r1a += in[2 * k + 3] * fk1;
        }
        output[i * 2 + 0] = l0 + l1;
        output[i * 2 + 1] = r0a + r1a;

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

static void resampler_process_multi_scalar(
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

    for (size_t i = 0; i < out_frames; ++i) {
        const float* __restrict in_base = padded_interleaved + n_in * channel_count;
        const float* __restrict f = poly_table + static_cast<size_t>(phase) * NUM_TAPS;
        float* __restrict out = output + i * channel_count;

        for (size_t ch = 0; ch < channel_count; ++ch) {
            out[ch] = 0.0f;
        }
        for (int k = 0; k < NUM_TAPS; ++k) {
            const float fk = f[k];
            const float* __restrict frame_in = in_base + static_cast<size_t>(k) * channel_count;
            for (size_t ch = 0; ch < channel_count; ++ch) {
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

// ============================================================================
// Core resample_mono implementation
// ============================================================================

static std::vector<float> resample_mono_impl(
    const float* input,
    size_t       input_frames,
    int          src_rate_hz,
    int          dst_rate_hz,
    bool         use_avx2,
    bool         use_neon)
{
#if !defined(AUDIO_IO_HAS_AVX2)
    (void)use_avx2;
#endif
#if !defined(AUDIO_IO_HAS_NEON)
    (void)use_neon;
#endif
    if (src_rate_hz <= 0 || dst_rate_hz <= 0) {
        return {};
    }
    if (input_frames == 0 || input == nullptr) return {};

    const std::vector<float> sizeLimit;
    const size_t maxInputFrames =
        std::min(sizeLimit.max_size() - NUM_TAPS,
                 static_cast<size_t>(
                     std::numeric_limits<std::ptrdiff_t>::max()) /
                     sizeof(float));
    if (input_frames > maxInputFrames) return {};

    if (src_rate_hz == dst_rate_hz) {
        return std::vector<float>(input, input + input_frames);
    }

    const int g = std::gcd(src_rate_hz, dst_rate_hz);
    const int L = dst_rate_hz / g;
    const int M = src_rate_hz / g;

    if (L > MAX_POLYPHASE_PHASES) {
        return {};
    }

    const auto poly_table = get_polyphase_table(L, M);

    if (input_frames > static_cast<size_t>(
            std::numeric_limits<int64_t>::max() / L)) {
        return {};
    }

    const int64_t scaledInputFrames = static_cast<int64_t>(input_frames) * L;
    const int64_t outputFrames =
        scaledInputFrames / M + (scaledInputFrames % M != 0 ? 1 : 0);
    if (static_cast<uint64_t>(outputFrames) > sizeLimit.max_size()) {
        return {};
    }

    const size_t out_frames = static_cast<size_t>(outputFrames);
    std::vector<float> output(out_frames);

    // Zero-pad input (31 leading zeros, 32 trailing zeros) for branch-free convolution.
    std::vector<float> padded_input(input_frames + NUM_TAPS, 0.0f);
    std::memcpy(padded_input.data() + 31, input, input_frames * sizeof(float));

#if defined(AUDIO_IO_HAS_AVX2)
    if (use_avx2) {
        resampler_process_mono_avx2(
            padded_input.data(), poly_table->data, out_frames, L, M, 0, 0,
            output.data());
    } else
#endif
#if defined(AUDIO_IO_HAS_NEON)
    if (use_neon) {
        resampler_process_mono_neon(
            padded_input.data(), poly_table->data, out_frames, L, M, 0, 0,
            output.data());
    } else
#endif
    {
        resampler_process_mono_scalar(
            padded_input.data(), poly_table->data, out_frames, L, M, 0, 0,
            output.data());
    }

    return output;
}

namespace detail {

bool resampler_avx2_available() {
    static const bool available = has_avx2();
    return available;
}

bool resampler_neon_available() {
    static const bool available = has_neon();
    return available;
}

std::vector<float> resample_mono_with_kernel(
    const float* input,
    size_t input_frames,
    int src_rate_hz,
    int dst_rate_hz,
    ResamplerKernel kernel)
{
    const bool use_avx2 = kernel == ResamplerKernel::AVX2;
    const bool use_neon = kernel == ResamplerKernel::NEON;
    if (use_avx2 && !resampler_avx2_available()) {
        return {};
    }
    if (use_neon && !resampler_neon_available()) {
        return {};
    }
    return resample_mono_impl(
        input, input_frames, src_rate_hz, dst_rate_hz, use_avx2, use_neon);
}

} // namespace detail

std::vector<float> resample_mono(
    const float* input,
    size_t input_frames,
    int src_rate_hz,
    int dst_rate_hz)
{
    return resample_mono_impl(
        input, input_frames, src_rate_hz, dst_rate_hz,
        detail::resampler_avx2_available(),
        detail::resampler_neon_available());
}

// ============================================================================
// StreamingSincResampler (Zero-branch padded history + AVX2 mono/stereo)
// ============================================================================

static uint64_t ceil_mul_div_u64(uint64_t value, uint64_t mul, uint64_t div) {
    const uint64_t quotient = value / div;
    const uint64_t remainder = value % div;
    if (quotient > std::numeric_limits<uint64_t>::max() / mul) {
        throw std::length_error("Streaming resampler output size overflow");
    }
    const uint64_t base = quotient * mul;
    const uint64_t remProd = remainder * mul;
    const uint64_t extra = remProd / div + (remProd % div != 0 ? 1 : 0);
    if (extra > std::numeric_limits<uint64_t>::max() - base) {
        throw std::length_error("Streaming resampler output size overflow");
    }
    const uint64_t result = base + extra;
    if (result > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        throw std::length_error("Streaming resampler output size overflow");
    }
    return result;
}

StreamingSincResampler::StreamingSincResampler(
    int src_rate_hz, int dst_rate_hz, size_t channel_count)
    : channel_count_(channel_count),
      use_avx2_(detail::resampler_avx2_available()),
      use_neon_(detail::resampler_neon_available()) {
    if (src_rate_hz <= 0 || dst_rate_hz <= 0 || channel_count == 0) return;
    const int divisor = std::gcd(src_rate_hz, dst_rate_hz);
    upsample_factor_ = dst_rate_hz / divisor;
    downsample_factor_ = src_rate_hz / divisor;
    if (upsample_factor_ > MAX_POLYPHASE_PHASES) {
        upsample_factor_ = 0;
        downsample_factor_ = 0;
        return;
    }
    polyphase_table_ = get_polyphase_table(upsample_factor_, downsample_factor_);
    // Initialize with 31 leading zero frames (logical frames -31..-1).
    input_buffer_.assign(31 * channel_count_, 0.0f);
}

bool StreamingSincResampler::isValid() const {
    return upsample_factor_ > 0 && downsample_factor_ > 0 &&
        channel_count_ > 0 && polyphase_table_ != nullptr;
}

size_t StreamingSincResampler::recommendedInputFrames(
    size_t output_frames) const {
    if (!isValid() || output_frames == 0) return 0;
    const uint64_t output = static_cast<uint64_t>(output_frames);
    const uint64_t maximum = std::numeric_limits<uint64_t>::max();
    if (output > (maximum - (upsample_factor_ - 1)) /
                     static_cast<uint64_t>(downsample_factor_)) {
        return std::max<size_t>(output_frames, 33);
    }
    uint64_t source_frames =
        (output * static_cast<uint64_t>(downsample_factor_) +
         static_cast<uint64_t>(upsample_factor_ - 1)) /
        static_cast<uint64_t>(upsample_factor_);
    const uint64_t minimum = std::max<uint64_t>(output, 33);
    source_frames = std::max<uint64_t>(33, source_frames);
    source_frames = std::min<uint64_t>(minimum, source_frames);
    return static_cast<size_t>(source_frames);
}

std::vector<float> StreamingSincResampler::process(
    const float* interleaved_input,
    size_t input_frames,
    bool end_of_input) {
    if (!isValid() || finished_ ||
        (input_frames > 0 && interleaved_input == nullptr)) {
        return {};
    }
    if (input_frames >
        (std::numeric_limits<size_t>::max)() / channel_count_) {
        throw std::length_error("Streaming resampler input size overflow");
    }
    const size_t input_samples = input_frames * channel_count_;
    const size_t trailing_zeros = end_of_input ? (32 * channel_count_) : 0;
    if (input_samples > input_buffer_.max_size() - input_buffer_.size() ||
        trailing_zeros > input_buffer_.max_size() - input_buffer_.size() - input_samples) {
        throw std::length_error("Streaming resampler input exceeds limits");
    }
    if (input_frames > static_cast<uint64_t>(
            std::numeric_limits<int64_t>::max()) - total_input_frames_) {
        throw std::length_error("Streaming resampler frame count overflow");
    }

    const uint64_t uL = static_cast<uint64_t>(upsample_factor_);
    const uint64_t uM = static_cast<uint64_t>(downsample_factor_);

    // Zero-copy one-shot fast path: avoid duplicating the entire input buffer
    // into input_buffer_ when a complete buffer is processed in a single call.
    if (next_output_frame_ == 0 && total_input_frames_ == 0 && end_of_input && input_frames >= 64) {
        total_input_frames_ = input_frames;
        finished_ = true;
        input_buffer_.clear();

        const uint64_t out_frames_u64 = ceil_mul_div_u64(total_input_frames_, uL, uM);
        if (out_frames_u64 == 0) {
            return {};
        }
        if (out_frames_u64 > std::numeric_limits<size_t>::max() / channel_count_) {
            throw std::length_error("Streaming resampler output exceeds limits");
        }
        const size_t out_frames = static_cast<size_t>(out_frames_u64);
        std::vector<float> output(out_frames * channel_count_);

        auto runSpan = [&](const float* padded_src, size_t count,
                           uint64_t start_out, uint64_t phys_origin, float* dst) {
            if (count == 0) return;
            if (channel_count_ == 1) {
#if defined(AUDIO_IO_HAS_AVX2)
                if (use_avx2_) {
                    resampler_process_mono_avx2(
                        padded_src, polyphase_table_->data, count,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                } else
#endif
#if defined(AUDIO_IO_HAS_NEON)
                if (use_neon_) {
                    resampler_process_mono_neon(
                        padded_src, polyphase_table_->data, count,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                } else
#endif
                {
                    resampler_process_mono_scalar(
                        padded_src, polyphase_table_->data, count,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                }
            } else if (channel_count_ == 2) {
#if defined(AUDIO_IO_HAS_AVX2)
                if (use_avx2_) {
                    resampler_process_stereo_avx2(
                        padded_src, polyphase_table_->data_stereo, count,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                } else
#endif
#if defined(AUDIO_IO_HAS_NEON)
                if (use_neon_) {
                    resampler_process_stereo_neon(
                        padded_src, polyphase_table_->data_stereo, count,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                } else
#endif
                {
                    resampler_process_stereo_scalar(
                        padded_src, polyphase_table_->data, count,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                }
            } else {
#if defined(AUDIO_IO_HAS_NEON)
                if (use_neon_) {
                    resampler_process_multi_neon(
                        padded_src, polyphase_table_->data, count, channel_count_,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                } else
#endif
                {
                    resampler_process_multi_scalar(
                        padded_src, polyphase_table_->data, count, channel_count_,
                        upsample_factor_, downsample_factor_, start_out, phys_origin, dst);
                }
            }
        };

        // First output frame with center >= 31: floor(i * M / L) >= 31 => i >= ceil(31 * L / M).
        const uint64_t bulk_start = std::min<uint64_t>(
            out_frames_u64, ceil_mul_div_u64(31, uL, uM));
        // Last output frame with center <= input_frames - 33 => i < ceil((input_frames - 32) * L / M).
        const uint64_t bulk_end = std::min<uint64_t>(
            out_frames_u64,
            std::max<uint64_t>(bulk_start, ceil_mul_div_u64(input_frames - 32, uL, uM)));

        // 1. Leading edge (needs 31 leading zeros)
        if (bulk_start > 0) {
            const size_t lead_copy = std::min<size_t>(input_frames, 96);
            std::vector<float> head((31 + lead_copy) * channel_count_, 0.0f);
            std::memcpy(head.data() + 31 * channel_count_, interleaved_input,
                        lead_copy * channel_count_ * sizeof(float));
            runSpan(head.data(), static_cast<size_t>(bulk_start), 0, 0, output.data());
        }

        // 2. Bulk interior: zero-copy directly from interleaved_input!
        //    For physical_origin = 31, n_in = center - 31 reads frames [center-31 .. center+32].
        if (bulk_end > bulk_start) {
            runSpan(interleaved_input,
                    static_cast<size_t>(bulk_end - bulk_start),
                    bulk_start, 31,
                    output.data() + static_cast<size_t>(bulk_start) * channel_count_);
        }

        // 3. Trailing edge (needs 32 trailing zeros)
        if (bulk_end < out_frames_u64) {
            const uint64_t q_tail = bulk_end / uL;
            const uint64_t r_tail = bulk_end % uL;
            const uint64_t tail_center = q_tail * uM + (r_tail * uM) / uL;
            const uint64_t tail_start_frame = (tail_center > 31) ? (tail_center - 31) : 0;
            const size_t tail_copy = static_cast<size_t>(input_frames - tail_start_frame);
            std::vector<float> tail((tail_copy + 32) * channel_count_, 0.0f);
            std::memcpy(tail.data(),
                        interleaved_input + static_cast<size_t>(tail_start_frame) * channel_count_,
                        tail_copy * channel_count_ * sizeof(float));
            runSpan(tail.data(),
                    static_cast<size_t>(out_frames_u64 - bulk_end),
                    bulk_end, tail_start_frame + 31,
                    output.data() + static_cast<size_t>(bulk_end) * channel_count_);
        }

        next_output_frame_ = out_frames_u64;
        return output;
    }

    if (input_samples > 0 || trailing_zeros > 0) {
        const size_t old_size = input_buffer_.size();
        const size_t needed = old_size + input_samples + trailing_zeros;
        if (input_buffer_.capacity() < needed) {
            input_buffer_.reserve(needed);
        }
        if (input_samples > 0) {
            input_buffer_.resize(old_size + input_samples);
            std::memcpy(
                input_buffer_.data() + old_size, interleaved_input,
                input_samples * sizeof(float));
        }
    }
    total_input_frames_ += input_frames;
    if (end_of_input) {
        finished_ = true;
        if (trailing_zeros > 0) {
            input_buffer_.insert(input_buffer_.end(), trailing_zeros, 0.0f);
        }
    }

    uint64_t output_limit = next_output_frame_;
    if (end_of_input) {
        output_limit = ceil_mul_div_u64(total_input_frames_, uL, uM);
    } else if (total_input_frames_ > 32) {
        output_limit = ceil_mul_div_u64(total_input_frames_ - 32, uL, uM);
    }

    const uint64_t out_frames_u64 =
        output_limit > next_output_frame_ ? (output_limit - next_output_frame_) : 0;
    if (out_frames_u64 == 0) {
        return {};
    }
    if (out_frames_u64 > std::numeric_limits<size_t>::max() / channel_count_) {
        throw std::length_error("Streaming resampler output exceeds limits");
    }
    const size_t out_frames = static_cast<size_t>(out_frames_u64);
    std::vector<float> output(out_frames * channel_count_);

    if (channel_count_ == 1) {
#if defined(AUDIO_IO_HAS_AVX2)
        if (use_avx2_) {
            resampler_process_mono_avx2(
                input_buffer_.data(), polyphase_table_->data, out_frames,
                upsample_factor_, downsample_factor_, next_output_frame_,
                physical_origin_, output.data());
        } else
#endif
#if defined(AUDIO_IO_HAS_NEON)
        if (use_neon_) {
            resampler_process_mono_neon(
                input_buffer_.data(), polyphase_table_->data, out_frames,
                upsample_factor_, downsample_factor_, next_output_frame_,
                physical_origin_, output.data());
        } else
#endif
        {
            resampler_process_mono_scalar(
                input_buffer_.data(), polyphase_table_->data, out_frames,
                upsample_factor_, downsample_factor_, next_output_frame_,
                physical_origin_, output.data());
        }
    } else if (channel_count_ == 2) {
#if defined(AUDIO_IO_HAS_AVX2)
        if (use_avx2_) {
            resampler_process_stereo_avx2(
                input_buffer_.data(), polyphase_table_->data_stereo, out_frames,
                upsample_factor_, downsample_factor_, next_output_frame_,
                physical_origin_, output.data());
        } else
#endif
#if defined(AUDIO_IO_HAS_NEON)
        if (use_neon_) {
            resampler_process_stereo_neon(
                input_buffer_.data(), polyphase_table_->data_stereo, out_frames,
                upsample_factor_, downsample_factor_, next_output_frame_,
                physical_origin_, output.data());
        } else
#endif
        {
            resampler_process_stereo_scalar(
                input_buffer_.data(), polyphase_table_->data, out_frames,
                upsample_factor_, downsample_factor_, next_output_frame_,
                physical_origin_, output.data());
        }
    } else {
#if defined(AUDIO_IO_HAS_NEON)
        if (use_neon_) {
            resampler_process_multi_neon(
                input_buffer_.data(), polyphase_table_->data, out_frames,
                channel_count_, upsample_factor_, downsample_factor_,
                next_output_frame_, physical_origin_, output.data());
        } else
#endif
        {
            resampler_process_multi_scalar(
                input_buffer_.data(), polyphase_table_->data, out_frames,
                channel_count_, upsample_factor_, downsample_factor_,
                next_output_frame_, physical_origin_, output.data());
        }
    }

    next_output_frame_ += out_frames;

    if (!end_of_input) {
        const uint64_t qn = next_output_frame_ / uL;
        const uint64_t rn = next_output_frame_ % uL;
        const uint64_t nextCenter = qn * uM + (rn * uM) / uL;
        if (nextCenter > physical_origin_) {
            const size_t buffered_frames = input_buffer_.size() / channel_count_;
            const size_t framesToRemove = static_cast<size_t>(
                std::min<uint64_t>(nextCenter - physical_origin_, buffered_frames));
            const size_t remain_frames = buffered_frames - framesToRemove;
            if (remain_frames > 0 && framesToRemove > 0) {
                std::memmove(
                    input_buffer_.data(),
                    input_buffer_.data() + framesToRemove * channel_count_,
                    remain_frames * channel_count_ * sizeof(float));
            }
            input_buffer_.resize(remain_frames * channel_count_);
            physical_origin_ += framesToRemove;
        }
    } else {
        input_buffer_.clear();
    }

    return output;
}

uint64_t StreamingSincResampler::seekToOutputFrame(uint64_t target_output_frame) {
    if (!isValid()) {
        reset();
        return 0;
    }
    const uint64_t uL = static_cast<uint64_t>(upsample_factor_);
    const uint64_t uM = static_cast<uint64_t>(downsample_factor_);
    const uint64_t q = target_output_frame / uL;
    const uint64_t r = target_output_frame % uL;
    const uint64_t center = q * uM + (r * uM) / uL;

    finished_ = false;
    next_output_frame_ = target_output_frame;
    if (center >= 31) {
        const uint64_t srcSeekFrame = center - 31;
        input_buffer_.clear();
        total_input_frames_ = srcSeekFrame;
        physical_origin_ = center;
        return srcSeekFrame;
    }

    input_buffer_.assign(31 * channel_count_, 0.0f);
    total_input_frames_ = 0;
    physical_origin_ = 0;
    return 0;
}

void StreamingSincResampler::reset() {
    total_input_frames_ = 0;
    next_output_frame_ = 0;
    physical_origin_ = 0;
    finished_ = false;
    input_buffer_.assign(31 * channel_count_, 0.0f);
}

// ============================================================================
// Channel conversion helpers
// ============================================================================

std::vector<float> stereo_to_mono(const float* input, size_t input_frames) {
    if (input_frames == 0 || input == nullptr) return {};
    const std::vector<float> sizeLimit;
    if (input_frames > sizeLimit.max_size()) return {};

    std::vector<float> mono(input_frames);
    float* __restrict dst = mono.data();
    size_t i = 0;
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    const float32x4_t half = vdupq_n_f32(0.5f);
    for (; i + 3 < input_frames; i += 4) {
        const float32x4x2_t lr = vld2q_f32(input + i * 2);
        vst1q_f32(dst + i, vmulq_f32(vaddq_f32(lr.val[0], lr.val[1]), half));
    }
#endif
    for (; i < input_frames; ++i) {
        dst[i] = (input[i * 2] + input[i * 2 + 1]) * 0.5f;
    }
    return mono;
}

std::vector<float> mono_to_stereo(const float* input, size_t input_frames) {
    if (input_frames == 0 || input == nullptr) return {};
    const std::vector<float> sizeLimit;
    if (input_frames > sizeLimit.max_size() / 2) return {};

    std::vector<float> stereo(input_frames * 2);
    float* __restrict dst = stereo.data();
    size_t i = 0;
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    for (; i + 3 < input_frames; i += 4) {
        const float32x4_t v = vld1q_f32(input + i);
        const float32x4x2_t lr = {{v, v}};
        vst2q_f32(dst + i * 2, lr);
    }
#endif
    for (; i < input_frames; ++i) {
        const float v = input[i];
        dst[i * 2]     = v;
        dst[i * 2 + 1] = v;
    }
    return stereo;
}

} // namespace resampler
} // namespace audio_io
