#pragma once

#include <cstddef>
#include <cstdint>

namespace audio_io::flac::simd {

// Returns true when built with ARM64 NEON acceleration enabled.
bool hasNeon() noexcept;

#if defined(AUDIO_IO_HAS_NEON)
// Computes windowed samples and autocorrelation lags 0..maxOrder using ARM64 NEON (float64x2 FMA).
void autocorrelationNeon(
    const int64_t* __restrict samples,
    const int32_t* __restrict samples32,
    size_t n,
    unsigned maxOrder,
    const double* __restrict window,
    double* __restrict windowed,
    double* __restrict ac) noexcept;

// Computes exact LPC residuals out[0..n-order) using ARM64 NEON (32-bit and 64-bit paths).
void computeLpcResidualsNeon(
    const int64_t* __restrict samples,
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    bool use32BitSafe,
    int64_t* __restrict out) noexcept;

// Folds signed int64 residuals into Rice unsigned form, returning sum and bitwise OR.
void foldAndSumResidualsNeon(
    const int64_t* __restrict res,
    size_t count,
    uint64_t* __restrict folded,
    uint64_t& outSum,
    uint64_t& outOr) noexcept;

// Accumulates exact quotient sums for Rice parameters (s0, s0+1, s0+2) in one pass.
void evalRiceSums3Neon(
    const uint64_t* __restrict folded,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept;

// Packs int32_t samples (known in [-32768, 32767]) into little-endian 16-bit bytes.
void packInt32ToLe16Neon(
    const int32_t* __restrict samples,
    size_t count,
    uint8_t* __restrict dst) noexcept;

// Computes int32 LPC residuals when sample*coeff fits safely inside int32 range.
void computeLpcResiduals32Neon(
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    int32_t* __restrict out32) noexcept;

// Folds signed int32 residuals into uint32 Rice form, returning 64-bit sum and OR.
void foldAndSumResiduals32Neon(
    const int32_t* __restrict res32,
    size_t count,
    uint32_t* __restrict folded32,
    uint64_t& outSum,
    uint64_t& outOr) noexcept;

// Accumulates exact quotient sums for Rice parameters (s0, s0+1, s0+2) from uint32 folded values.
void evalRiceSums3_32Neon(
    const uint32_t* __restrict folded32,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept;

// Single-pass Fixed 0..4 L1 sums + constant/wasted-bits scan for bitDepth <= 26.
void estimateFixedOrders32Neon(
    const int64_t* __restrict samples,
    size_t n,
    bool& outIsConst,
    uint64_t& outOrAll,
    uint64_t outRawSumAbs[5]) noexcept;

// Narrows int64 samples to int32 using NEON uzp1.
void narrowInt64ToInt32Neon(
    const int64_t* __restrict src,
    size_t count,
    int32_t* __restrict dst) noexcept;

// Un-decorrelates stereo int64 channel arrays into interleaved int32 PCM and returns false if any sample exceeds [minVal, maxVal].
bool stereoUndecorrelateNeon(
    const int64_t* __restrict c0,
    const int64_t* __restrict c1,
    size_t nBlock,
    uint64_t channelAssignment,
    int32_t minVal,
    int32_t maxVal,
    int32_t* __restrict dst) noexcept;

// Converts int32 PCM (bitDepth <= 24) to normalized float via exact power-of-two NEON scaling.
void scaleInt32ToFloatNeon(
    const int32_t* __restrict src,
    size_t count,
    float invScale,
    float* __restrict dst) noexcept;

// Converts normalized float samples to clamped rounded int32 (bitDepth <= 23) using NEON vrndnq_f32.
bool scaleFloatToInt32Neon(
    const float* __restrict src,
    size_t count,
    float scale,
    int32_t minVal,
    int32_t maxVal,
    int32_t* __restrict dst) noexcept;
#endif

} // namespace audio_io::flac::simd
