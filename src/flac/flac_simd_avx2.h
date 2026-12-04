#pragma once

#include <cstddef>
#include <cstdint>

namespace audio_io::flac::simd {

// Runtime CPUID check for AVX2 + FMA + OSXSAVE (XMM/YMM state enabled).
// Returns false when compiled without AUDIO_IO_HAS_AVX2_FMA.
bool hasAvx2Fma() noexcept;

#if defined(AUDIO_IO_HAS_AVX2_FMA)
// Computes windowed samples and autocorrelation lags 0..maxOrder using AVX2+FMA.
void autocorrelationAvx2Fma(
    const int64_t* __restrict samples,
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
#endif

} // namespace audio_io::flac::simd
