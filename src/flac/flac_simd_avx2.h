#pragma once

#include <cstddef>
#include <cstdint>

namespace audio_io::flac::simd {

// Runtime CPUID check for AVX2 + FMA + OSXSAVE (XMM/YMM state enabled).
// Returns false when compiled without AUDIO_IO_HAS_AVX2_FMA.
bool hasAvx2Fma() noexcept;

#if defined(AUDIO_IO_HAS_AVX2_FMA)
// Computes windowed samples and autocorrelation lags 0..maxOrder using AVX2+FMA.
// If samples32 != nullptr, loads int32_t directly via _mm256_cvtepi32_pd.
void autocorrelationAvx2Fma(
    const int64_t* __restrict samples,
    const int32_t* __restrict samples32,
    size_t n,
    unsigned maxOrder,
    const double* __restrict window,
    double* __restrict windowed,
    double* __restrict ac) noexcept;

// Computes exact LPC residuals out[0..n-order) using AVX2.
// samples32 must have capacity >= n and contain samples[0..n) when use32BitSafe
// or samplesFitInt32 is true.
void computeLpcResidualsAvx2(
    const int64_t* __restrict samples,
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    bool use32BitSafe,
    int64_t* __restrict out) noexcept;

// Folds signed int64 residuals into Rice unsigned form, returning sum and bitwise OR.
void foldAndSumResidualsAvx2(
    const int64_t* __restrict res,
    size_t count,
    uint64_t* __restrict folded,
    uint64_t& outSum,
    uint64_t& outOr) noexcept;

// Accumulates exact quotient sums for Rice parameters (s0, s0+1, s0+2) in one pass.
void evalRiceSums3Avx2(
    const uint64_t* __restrict folded,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept;

// Computes exact 32-bit LPC residuals out[0..n-order) using 8-wide AVX2 (for 32-bit-safe frames).
void computeLpcResiduals32Avx2(
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    int32_t* __restrict out) noexcept;

// Folds signed int32 residuals into uint32 Rice form using 8-wide AVX2, returning sum and OR.
void foldAndSumResiduals32Avx2(
    const int32_t* __restrict res,
    size_t count,
    uint32_t* __restrict folded,
    uint64_t& outSum,
    uint64_t& outOr) noexcept;

// Accumulates exact quotient sums for Rice parameters (s0, s0+1, s0+2) on uint32 folded residuals.
void evalRiceSums3_32Avx2(
    const uint32_t* __restrict folded,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept;

// Packs int32_t samples (known in [-32768, 32767]) into little-endian 16-bit bytes.
void packInt32ToLe16Avx2(
    const int32_t* __restrict samples,
    size_t count,
    uint8_t* __restrict dst) noexcept;
#endif

} // namespace audio_io::flac::simd
