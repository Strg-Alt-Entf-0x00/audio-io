// cpu_features.cpp - Centralized runtime CPU/SIMD feature detection

#include "common/cpu_features.h"

#include <atomic>

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#include <intrin.h>
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__i386__) || defined(__x86_64__))
#include <cpuid.h>
#endif

namespace audio_io::simd {
namespace {

std::atomic<int> gSimdOverride{-1};

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
inline void queryCpuid(int leaf, int subleaf, int regs[4]) noexcept {
    __cpuidex(regs, leaf, subleaf);
}
inline uint64_t readXcr0() noexcept {
    return _xgetbv(0);
}
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__i386__) || defined(__x86_64__))
inline void queryCpuid(int leaf, int subleaf, int regs[4]) noexcept {
    __cpuid_count(leaf, subleaf, regs[0], regs[1], regs[2], regs[3]);
}
inline uint64_t readXcr0() noexcept {
    uint32_t eax = 0;
    uint32_t edx = 0;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return (static_cast<uint64_t>(edx) << 32) | eax;
}
#endif

CpuFeatures probeHardware() noexcept {
    CpuFeatures f{};

#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
    int regs[4] = {0, 0, 0, 0};
    queryCpuid(0, 0, regs);
    const int maxLeaf = regs[0];
    if (maxLeaf >= 1) {
        queryCpuid(1, 0, regs);
        f.hasSse2 = ((regs[3] >> 26) & 1) != 0;
        const bool hasOsxsave = ((regs[2] >> 27) & 1) != 0;
        const bool hasAvx = ((regs[2] >> 28) & 1) != 0;
        const bool hasFma = ((regs[2] >> 12) & 1) != 0;

        if (f.hasSse2) {
            f.bestLevel = SimdLevel::Sse2;
        }
        if (hasOsxsave && hasAvx && maxLeaf >= 7 && (readXcr0() & 0x6u) == 0x6u) {
            queryCpuid(7, 0, regs);
            f.hasAvx2 = ((regs[1] >> 5) & 1) != 0;
            f.hasFma = hasFma;
            if (f.hasAvx2 && f.hasFma) {
                f.bestLevel = SimdLevel::Avx2Fma;
            }
        }
    }
#elif defined(__aarch64__) || defined(_M_ARM64)
    // AdvSIMD (NEON) is mandatory on AArch64 / ARM64.
    f.hasNeon = true;
    f.bestLevel = SimdLevel::Neon;
#elif defined(__ARM_NEON) || defined(__ARM_NEON__)
    // Compiled explicitly with ARMv7 NEON support.
    f.hasNeon = true;
    f.bestLevel = SimdLevel::Neon;
#endif

    return f;
}

} // namespace

const CpuFeatures& detectCpuFeatures() noexcept {
    static const CpuFeatures cached = probeHardware();
    return cached;
}

SimdLevel activeSimdLevel() noexcept {
    const CpuFeatures& hw = detectCpuFeatures();
    const int ov = gSimdOverride.load(std::memory_order_relaxed);
    if (ov < 0) return hw.bestLevel;

    switch (static_cast<SimdLevel>(ov)) {
        case SimdLevel::Scalar:
            return SimdLevel::Scalar;
        case SimdLevel::Sse2:
            return hw.hasSse2 ? SimdLevel::Sse2 : SimdLevel::Scalar;
        case SimdLevel::Avx2Fma:
            if (hw.hasAvx2 && hw.hasFma) return SimdLevel::Avx2Fma;
            return hw.hasSse2 ? SimdLevel::Sse2 : SimdLevel::Scalar;
        case SimdLevel::Neon:
            return hw.hasNeon ? SimdLevel::Neon : SimdLevel::Scalar;
        default:
            return SimdLevel::Scalar;
    }
}

bool useSse2() noexcept {
    const SimdLevel lvl = activeSimdLevel();
    return lvl == SimdLevel::Sse2 || lvl == SimdLevel::Avx2Fma;
}

bool useAvx2Fma() noexcept {
#if defined(AUDIO_IO_HAS_AVX2_FMA) || defined(AUDIO_IO_HAS_AVX2)
    return activeSimdLevel() == SimdLevel::Avx2Fma;
#else
    return false;
#endif
}

bool useNeon() noexcept {
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__ARM_NEON) || defined(__ARM_NEON__)
    return activeSimdLevel() == SimdLevel::Neon;
#else
    return false;
#endif
}

void setSimdOverride(int levelOverride) noexcept {
    gSimdOverride.store(levelOverride, std::memory_order_relaxed);
}

const char* simdLevelName(SimdLevel level) noexcept {
    switch (level) {
        case SimdLevel::Scalar:  return "scalar";
        case SimdLevel::Sse2:    return "sse2";
        case SimdLevel::Avx2Fma: return "avx2+fma";
        case SimdLevel::Neon:    return "neon";
        default:                 return "unknown";
    }
}

} // namespace audio_io::simd
