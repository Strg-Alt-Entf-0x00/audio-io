// cpu_features.h - Centralized runtime CPU/SIMD feature detection
// Part of audio-io
// Supports x86/x86-64 (SSE2, AVX2+FMA) and ARM64 (NEON) with deterministic
// test overrides so all SIMD kernels can be validated against Scalar reference.

#pragma once

#include <cstdint>

namespace audio_io::simd {

enum class SimdLevel : uint8_t {
    Scalar  = 0,
    Sse2    = 1,
    Avx2Fma = 2,
    Neon    = 3
};

struct CpuFeatures {
    bool hasSse2 = false;
    bool hasAvx2 = false;
    bool hasFma  = false;
    bool hasNeon = false;
    SimdLevel bestLevel = SimdLevel::Scalar;
};

// Detects host CPU SIMD capabilities once (thread-safe) and caches the result.
const CpuFeatures& detectCpuFeatures() noexcept;

// Returns the active SIMD level taking any test override into account.
SimdLevel activeSimdLevel() noexcept;

// Convenience queries respecting the active test override.
bool useSse2() noexcept;
bool useAvx2Fma() noexcept;
bool useNeon() noexcept;

// Override active SIMD level for testing (-1 = auto/reset to hardware detection).
void setSimdOverride(int levelOverride) noexcept;

// Human-readable name ("scalar", "sse2", "avx2+fma", "neon").
const char* simdLevelName(SimdLevel level) noexcept;

} // namespace audio_io::simd
