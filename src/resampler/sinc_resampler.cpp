// sinc_resampler.cpp - High-quality Windowed-Sinc audio resampler (internal)
// Part of audio-io-1.0.0
//
// Algorithm details:
//   1. Compute GCD-reduced rational ratio P/Q (src_rate/P -> dst_rate/Q).
//   2. Build a Kaiser-windowed Sinc filter at the Nyquist of the lower rate.
//   3. Polyphase decomposition: for each output sample, apply the correct
//      filter phase to the input without materializing the upsampled buffer.
//
// Kaiser window parameter beta=8.0 gives ~80dB stopband attenuation.
// Filter half-length = 32 taps per polyphase phase.

#include "sinc_resampler.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <mutex>
#include <map>
#include <stdexcept>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace audio_io {
namespace resampler {

// ============================================================================
// Math helpers
// ============================================================================

// Modified Bessel function of the first kind, order 0 (for Kaiser window).
// Uses the series expansion: I0(x) = sum_{k=0}^{inf} ((x/2)^k / k!)^2
static double bessel_i0(double x) {
    double sum  = 1.0;
    double term = 1.0;
    double half = x * 0.5;
    for (int k = 1; k <= 30; ++k) {
        term *= (half / k) * (half / k);
        sum  += term;
        if (term < sum * 1e-15) break;
    }
    return sum;
}

// Normalized sinc: sinc(x) = sin(pi*x) / (pi*x), sinc(0) = 1
static double sinc(double x) {
    if (std::fabs(x) < 1e-12) return 1.0;
    const double px = M_PI * x;
    return std::sin(px) / px;
}

// ============================================================================
// Filter construction
// ============================================================================

// Build a Kaiser-windowed lowpass FIR filter.
//   cutoff_hz:    cutoff frequency in normalized units [0, 0.5] (0.5 = Nyquist)
//   half_length:  half the filter length (total = 2*half_length + 1 taps)
//   beta:         Kaiser window beta (8.0 -> ~80dB attenuation)
// Returns filter coefficients centered around index half_length.
static std::vector<double> build_kaiser_sinc(int half_length, double cutoff_norm, double beta) {
    const int   length    = 2 * half_length + 1;
    const double i0_beta  = bessel_i0(beta);

    std::vector<double> h(length);
    for (int n = 0; n < length; ++n) {
        double x  = n - half_length;
        // Kaiser window
        double r  = 1.0 - (x / half_length) * (x / half_length);
        double w  = bessel_i0(beta * std::sqrt(std::max(0.0, r))) / i0_beta;
        // Windowed sinc (lowpass at cutoff_norm * 2, so we multiply by 2*cutoff)
        h[n] = w * 2.0 * cutoff_norm * sinc(2.0 * cutoff_norm * x);
    }
    return h;
}

// ============================================================================
// Core resample_mono implementation
// ============================================================================

// SIMD includes (x86/x64 only)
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

// Check AVX2 support at runtime (x86/x64 only)
static bool has_avx2() {
#if defined(AUDIO_IO_HAS_AVX2) && defined(HAS_X86_SIMD)
  #ifdef _MSC_VER
    int cpuInfo[4];
    __cpuid(cpuInfo, 0);
    if (cpuInfo[0] < 7) return false;
    __cpuid(cpuInfo, 1);
    if ((cpuInfo[2] & (1 << 27)) && (cpuInfo[2] & (1 << 28)) &&
        (read_xcr0() & 0x6) == 0x6) {
        __cpuidex(cpuInfo, 7, 0);
        return (cpuInfo[1] & (1 << 5)) != 0; // AVX2
    }
  #else
    // GCC/Clang
    unsigned int eax, ebx, ecx, edx;
    if (__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
        if ((ecx & bit_AVX) && (ecx & bit_OSXSAVE) &&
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

// Filter Cache for Resampler (2D Polyphase Table)
struct FilterCacheKey {
    int L, M;
    bool operator<(const FilterCacheKey& other) const {
        if (L != other.L) return L < other.L;
        return M < other.M;
    }
};

static std::mutex g_filterCacheMutex;
static std::map<FilterCacheKey, std::vector<std::vector<float>>> g_filterCache;

constexpr int NUM_TAPS = 64;
constexpr int HALF_TAPS = 32;
constexpr int MAX_POLYPHASE_PHASES = 4096;

#if defined(AUDIO_IO_HAS_AVX2)
float resampler_dot_product_avx2(const float* input, const float* filter);
#endif

// Build 2D Polyphase Table
static std::vector<std::vector<float>> build_polyphase_table(int L, double cutoff_norm, double beta) {
    std::vector<std::vector<float>> table(L, std::vector<float>(NUM_TAPS, 0.0f));
    const int half_len = HALF_TAPS * L;
    auto h_proto = build_kaiser_sinc(half_len, cutoff_norm, beta);

    for (int phase = 0; phase < L; ++phase) {
        for (int k = 0; k < NUM_TAPS; ++k) {
            int old_k = k - 31; // maps k in [0, 63] to [-31, 32]
            int h_idx = half_len - old_k * L + phase;
            if (h_idx >= 0 && h_idx < static_cast<int>(h_proto.size())) {
                table[phase][k] = static_cast<float>(h_proto[h_idx] * L); // pre-multiply gain L
            }
        }
    }
    return table;
}

static std::vector<std::vector<float>> get_polyphase_table(int L, int M) {
    const double cutoff_norm = 0.5 / std::max(L, M);
    std::lock_guard<std::mutex> lock(g_filterCacheMutex);
    FilterCacheKey key{L, M};
    auto it = g_filterCache.find(key);
    if (it != g_filterCache.end()) return it->second;

    auto table = build_polyphase_table(L, cutoff_norm, 8.0);
    g_filterCache.emplace(key, table);
    return table;
}

static std::vector<float> resample_mono_impl(
    const float* input,
    size_t       input_frames,
    int          src_rate_hz,
    int          dst_rate_hz,
    bool         use_avx2)
{
#if !defined(AUDIO_IO_HAS_AVX2)
    (void)use_avx2;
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
    const int M = src_rate_hz  / g;

    if (L > MAX_POLYPHASE_PHASES) {
        return {};
    }

    const auto poly_table = get_polyphase_table(L, M);

    if (input_frames > static_cast<size_t>(
            std::numeric_limits<int64_t>::max() / L)) {
        return {};
    }

    const int64_t scaledInputFrames =
        static_cast<int64_t>(input_frames) * L;
    const int64_t outputFrames =
        scaledInputFrames / M + (scaledInputFrames % M != 0 ? 1 : 0);
    if (static_cast<uint64_t>(outputFrames) > sizeLimit.max_size()) {
        return {};
    }

    const size_t out_frames = static_cast<size_t>(outputFrames);
    std::vector<float> output(out_frames);

    // Zero-pad input to avoid bounds checking in the inner loop
    // input index maps: n_in_int + old_k. old_k goes down to -31 and up to +32.
    // So we need 31 padding zeros at the start and 32 at the end.
    std::vector<float> padded_input(input_frames + NUM_TAPS, 0.0f);
    std::memcpy(padded_input.data() + 31, input, input_frames * sizeof(float));

    for (size_t n_out = 0; n_out < out_frames; ++n_out) {
        const int64_t numerator = static_cast<int64_t>(n_out) * M;
        const int64_t n_in_int  = numerator / L;
        const int     phase     = static_cast<int>(numerator % L);

        const float* in_ptr = padded_input.data() + n_in_int;
        const float* f_ptr  = poly_table[phase].data();

        float acc = 0.0f;

#if defined(AUDIO_IO_HAS_AVX2)
        if (use_avx2) {
            acc = resampler_dot_product_avx2(in_ptr, f_ptr);
        } else
#endif
        {
            // Portable scalar fallback (ARM, non-AVX2 x86, etc.)
            for (int k = 0; k < NUM_TAPS; ++k) {
                acc += in_ptr[k] * f_ptr[k];
            }
        }

        output[n_out] = acc;
    }

    return output;
}

namespace detail {

bool resampler_avx2_available() {
    return has_avx2();
}

std::vector<float> resample_mono_with_kernel(
    const float* input,
    size_t input_frames,
    int src_rate_hz,
    int dst_rate_hz,
    ResamplerKernel kernel)
{
    const bool use_avx2 = kernel == ResamplerKernel::AVX2;
    if (use_avx2 && !has_avx2()) {
        return {};
    }
    return resample_mono_impl(
        input, input_frames, src_rate_hz, dst_rate_hz, use_avx2);
}

} // namespace detail

std::vector<float> resample_mono(
    const float* input,
    size_t input_frames,
    int src_rate_hz,
    int dst_rate_hz)
{
    static const bool use_avx2 = has_avx2();
    return resample_mono_impl(
        input, input_frames, src_rate_hz, dst_rate_hz, use_avx2);
}

StreamingSincResampler::StreamingSincResampler(
    int src_rate_hz, int dst_rate_hz, size_t channel_count)
    : channel_count_(channel_count) {
    if (src_rate_hz <= 0 || dst_rate_hz <= 0 || channel_count == 0) return;
    const int divisor = std::gcd(src_rate_hz, dst_rate_hz);
    upsample_factor_ = dst_rate_hz / divisor;
    downsample_factor_ = src_rate_hz / divisor;
    if (upsample_factor_ > MAX_POLYPHASE_PHASES) {
        upsample_factor_ = 0;
        downsample_factor_ = 0;
        return;
    }
    polyphase_table_ = get_polyphase_table(
        upsample_factor_, downsample_factor_);
}

bool StreamingSincResampler::isValid() const {
    return upsample_factor_ > 0 && downsample_factor_ > 0 &&
        channel_count_ > 0 && !polyphase_table_.empty();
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
    if (input_samples > input_buffer_.max_size() - input_buffer_.size()) {
        throw std::length_error("Streaming resampler input exceeds limits");
    }
    if (input_frames > static_cast<uint64_t>(
            std::numeric_limits<int64_t>::max()) - total_input_frames_) {
        throw std::length_error("Streaming resampler frame count overflow");
    }
    if (input_samples > 0) {
        input_buffer_.insert(
            input_buffer_.end(), interleaved_input,
            interleaved_input + input_samples);
    }
    total_input_frames_ += input_frames;
    if (end_of_input) finished_ = true;

    uint64_t output_limit = std::numeric_limits<uint64_t>::max();
    if (end_of_input) {
        const uint64_t input = total_input_frames_;
        const uint64_t divisor =
            static_cast<uint64_t>(downsample_factor_);
        const uint64_t multiplier =
            static_cast<uint64_t>(upsample_factor_);
        const uint64_t quotient = input / divisor;
        const uint64_t remainder = input % divisor;
        if (quotient >
            std::numeric_limits<uint64_t>::max() / multiplier) {
            throw std::length_error("Streaming resampler output size overflow");
        }
        output_limit = quotient * multiplier;
        const uint64_t remainderProduct = remainder * multiplier;
        const uint64_t extra = remainderProduct / divisor +
            (remainderProduct % divisor != 0 ? 1 : 0);
        if (extra > std::numeric_limits<uint64_t>::max() - output_limit) {
            throw std::length_error("Streaming resampler output size overflow");
        }
        output_limit += extra;
        if (output_limit > static_cast<uint64_t>(
                std::numeric_limits<int64_t>::max())) {
            throw std::length_error("Streaming resampler output size overflow");
        }
    }

    std::vector<float> output;
    for (;;) {
        if (end_of_input && next_output_frame_ >= output_limit) break;
        if (next_output_frame_ >
            std::numeric_limits<uint64_t>::max() /
                static_cast<uint64_t>(downsample_factor_)) {
            throw std::length_error("Streaming resampler phase overflow");
        }
        const uint64_t numerator =
            next_output_frame_ *
            static_cast<uint64_t>(downsample_factor_);
        const uint64_t center =
            numerator / static_cast<uint64_t>(upsample_factor_);
        const int phase = static_cast<int>(
            numerator % static_cast<uint64_t>(upsample_factor_));
        if (!end_of_input &&
            (center > total_input_frames_ ||
             total_input_frames_ - center <= 32)) {
            break;
        }
        if (next_output_frame_ >= static_cast<uint64_t>(
                std::numeric_limits<int64_t>::max())) {
            throw std::length_error("Streaming resampler position overflow");
        }
        if (channel_count_ > output.max_size() - output.size()) {
            throw std::length_error("Streaming resampler output exceeds limits");
        }
        const float* filter = polyphase_table_[phase].data();
        for (size_t channel = 0; channel < channel_count_; ++channel) {
            float accumulator = 0.0f;
            for (int tap = 0; tap < NUM_TAPS; ++tap) {
                const int offset = tap - 31;
                uint64_t input_frame = 0;
                bool hasInput = true;
                if (offset < 0) {
                    const uint64_t distance =
                        static_cast<uint64_t>(-offset);
                    if (center < distance) {
                        hasInput = false;
                    } else {
                        input_frame = center - distance;
                    }
                } else {
                    input_frame = center + static_cast<uint64_t>(offset);
                }
                if (!hasInput || input_frame >= total_input_frames_) continue;
                if (input_frame < buffer_start_frame_) {
                    throw std::logic_error(
                        "Streaming resampler discarded required history");
                }
                const uint64_t buffer_frame =
                    input_frame - buffer_start_frame_;
                if (buffer_frame >
                    std::numeric_limits<size_t>::max() / channel_count_) {
                    throw std::length_error(
                        "Streaming resampler buffer index overflow");
                }
                const size_t sample_index =
                    static_cast<size_t>(buffer_frame) * channel_count_ +
                    channel;
                if (sample_index >= input_buffer_.size()) {
                    throw std::logic_error(
                        "Streaming resampler input buffer is inconsistent");
                }
                accumulator += input_buffer_[sample_index] * filter[tap];
            }
            output.push_back(accumulator);
        }
        ++next_output_frame_;
    }

    if (next_output_frame_ >
        std::numeric_limits<uint64_t>::max() /
            static_cast<uint64_t>(downsample_factor_)) {
        throw std::length_error("Streaming resampler phase overflow");
    }
    const uint64_t nextNumerator =
        next_output_frame_ *
        static_cast<uint64_t>(downsample_factor_);
    const uint64_t nextCenter =
        nextNumerator / static_cast<uint64_t>(upsample_factor_);
    const uint64_t keepFrom = nextCenter > 31 ? nextCenter - 31 : 0;
    if (keepFrom > buffer_start_frame_) {
        const uint64_t framesToRemove = std::min<uint64_t>(
            keepFrom - buffer_start_frame_,
            input_buffer_.size() / channel_count_);
        const size_t samplesToRemove =
            static_cast<size_t>(framesToRemove) * channel_count_;
        input_buffer_.erase(
            input_buffer_.begin(),
            input_buffer_.begin() + static_cast<std::ptrdiff_t>(samplesToRemove));
        buffer_start_frame_ += framesToRemove;
    }
    return output;
}

void StreamingSincResampler::reset() {
    total_input_frames_ = 0;
    next_output_frame_ = 0;
    buffer_start_frame_ = 0;
    finished_ = false;
    input_buffer_.clear();
}

// ============================================================================
// Channel conversion helpers
// ============================================================================

std::vector<float> stereo_to_mono(const float* input, size_t input_frames) {
    if (input_frames == 0 || input == nullptr) return {};
    const std::vector<float> sizeLimit;
    if (input_frames > sizeLimit.max_size()) return {};

    std::vector<float> mono(input_frames);
    for (size_t i = 0; i < input_frames; ++i) {
        mono[i] = (input[i * 2] + input[i * 2 + 1]) * 0.5f;
    }
    return mono;
}

std::vector<float> mono_to_stereo(const float* input, size_t input_frames) {
    if (input_frames == 0 || input == nullptr) return {};
    const std::vector<float> sizeLimit;
    if (input_frames > sizeLimit.max_size() / 2) return {};

    std::vector<float> stereo(input_frames * 2);
    for (size_t i = 0; i < input_frames; ++i) {
        stereo[i * 2]     = input[i];
        stereo[i * 2 + 1] = input[i];
    }
    return stereo;
}

} // namespace resampler
} // namespace audio_io
