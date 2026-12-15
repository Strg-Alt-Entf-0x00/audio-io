// vorbis_mdct_simd.h - Isolated AVX2+FMA and ARM64 NEON radix-2 FFT kernels for Vorbis MDCT/IMDCT
// Part of audio-io

#pragma once

#include <cstddef>

namespace audio_io::vorbis::detail::simd {

#if defined(AUDIO_IO_HAS_AVX2_FMA)
void fftRadix2Avx2Fma(
    float* re,
    float* im,
    size_t n4,
    const float* stageCos,
    const float* stageSin) noexcept;
#endif

#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
void fftRadix2Neon(
    float* re,
    float* im,
    size_t n4,
    const float* stageCos,
    const float* stageSin) noexcept;
#endif

} // namespace audio_io::vorbis::detail::simd
