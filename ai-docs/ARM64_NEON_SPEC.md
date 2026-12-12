# ARM32 / ARM64 NEON SIMD Handoff Specification (`audio-io`)

This specification is the exact engineering contract for the companion AI / developer implementing ARM32 (`armhf` + NEON) and ARM64 (`AArch64` / Apple Silicon / Raspberry Pi / Android) SIMD acceleration in `audio-io`.

> **Design Rule:** All x86_64/SSE2/AVX2+FMA code is already complete and verified on x86_64 Linux. Do **not** modify x86 code paths; plug ARM NEON cleanly into the existing dispatch hooks below.

---

## 1. Centralized Runtime CPU Detection Hook

**Files already prepared:**
- `src/common/cpu_features.h`
- `src/common/cpu_features.cpp`

`audio_io::cpu::getCpuFeatures()` returns a cached `CpuFeatures` struct containing:
- `hasSse2`, `hasAvx2`, `hasFma` (x86/x64)
- `hasNeon` (AArch64 always `true`; ARM32 queried via `getauxval(AT_HWCAP) & HWCAP_NEON` on Linux or `IsProcessorFeaturePresent(PF_ARM_NEON_INSTRUCTIONS_AVAILABLE)` on Windows)
- `hasArmDotProd` (`HWCAP_ASIMDDP` / `sysctlbyname("hw.optional.arm.FEAT_DotProd")`)
- `hasArmSve` (`HWCAP_SVE`)

### Action Required on ARM
1. Verify `src/common/cpu_features.cpp` compiles cleanly on your target toolchain (GCC/Clang Linux ARM32/ARM64, Android NDK, Apple Clang ARM64, MSVC ARM64).
2. Add Apple `sysctlbyname` detection inside `#elif defined(__APPLE__) && defined(__aarch64__)` for `hasArmDotProd` (`hasNeon` is architectural and always `true` on AArch64).

---

## 2. Priority NEON Kernel Modules (Highest ROI First)

### 2.1 Sinc Resampler (`src/resampler/`)
- **Reference:** `src/resampler/sinc_resampler.cpp` (scalar) and `src/resampler/sinc_resampler_avx2.cpp` (AVX2+FMA).
- **New File:** `src/resampler/sinc_resampler_neon.cpp` + `src/resampler/sinc_resampler_neon.h`.
- **Target Macro:** `AUDIO_IO_HAS_NEON_RESAMPLER=1`.
- **Hot Kernel:** Polyphase FIR dot product (`vfmaq_f32` on 4-wide `float32x4_t` accumulators, 2x/4x unrolled to hide 4-cycle FMA latency on Cortex-A72/A76/Apple M-series).
- **Accuracy Requirement:** Max abs error `<= 1e-6` vs scalar in `tests/resampler/test_sinc_resampler.cpp`.

### 2.2 MP3 Decoder & Encoder (`src/mp3/simd/`)
- **Reference:**
  - `src/mp3/common/mpeg_layer3_simd_dispatch.h`
  - `src/mp3/simd/mpeg_layer3_simd_scalar.h`
  - `src/mp3/simd/mpeg_layer3_simd_avx2_fma.h` & `.c`
- **New Files:** `src/mp3/simd/mpeg_layer3_simd_neon.h` and `src/mp3/simd/mpeg_layer3_simd_neon.c`.
- **Target Macro:** `AUDIO_IO_HAS_NEON=1` -> defines `MPEG_LAYER3_HAS_NEON 1`.
- **Exact C11 Kernel Signatures to Match:**
  1. `mpeg_layer3_neon_analysis_filterbank(const float *restrict in, float *restrict out)`
  2. `mpeg_layer3_neon_synthesis_head(const float *restrict in, float *restrict out)`
  3. `mpeg_layer3_neon_synthesis_window(const float *restrict ring, const float *restrict filter, float *restrict pcm_out, int channel_stride)`
  4. `mpeg_layer3_neon_synthesis_filter_18(...)` & `mpeg_layer3_neon_synthesis_filter_18_stereo(...)`
  5. `mpeg_layer3_neon_imdct36(const float *restrict in, float *restrict out)`
  6. `mpeg_layer3_neon_pow34(const float *restrict in, float *restrict out, size_t n)`
  7. `mpeg_layer3_neon_quantization_error(const float *restrict xr, const float *restrict xr34, const float *restrict quant, size_t n, int ix_max, float step, float istep)`
- **Verification:** `tests/mp3/test_simd_kernels.c` and `tests/mp3/test_portable_simd_dispatch.c` must pass bit-for-bit (or within existing float tolerance `< 1e-5`).

### 2.3 FLAC LPC Prediction & Autocorrelation (`src/flac/`)
- **Reference:** `src/flac/flac_simd_avx2.h` and `src/flac/flac_simd_avx2.cpp`.
- **New Files:** `src/flac/flac_simd_neon.h` and `src/flac/flac_simd_neon.cpp`.
- **Target Macro:** `AUDIO_IO_HAS_NEON=1`.
- **Hot Kernels:**
  - Windowed autocorrelation (`double` on AArch64 `float64x2_t` via `vfmaq_f64`; scalar `double` fallback on ARM32 because ARMv7 NEON lacks `float64x2_t`!).
  - Fixed/LPC residual calculation (`int32x4_t` / `int64x2_t` via `vmlal_s32` to avoid 32-bit overflow!).
  - **CRITICAL:** FLAC is **bit-exact lossless**. Every NEON residual/LPC kernel MUST produce **100% bit-identical** PCM samples and MD5 hashes to the scalar path (`tests/flac/test_flac_codec.cpp` + `test_flac_integration.cpp`).

### 2.4 Clean-Room Vorbis I MDCT / IMDCT (`src/vorbis/vorbis_mdct.h`)
- **Hot Kernel:** `VorbisMdctPlan::fftInPlace` (radix-2 complex butterfly over `N/4` = 64 or 512 points) + pre/post twiddle loops + overlap-add windowing.
- **Optimization:** Vectorize stages `len >= 8` (half-size `>= 4`) using `float32x4_t` (`vmlaq_f32` / `vmlsq_f32`) with 16-byte aligned scratch buffers.
- **Accuracy Requirement:** Maintain `RMS diff < 1e-6` vs FFmpeg `libvorbis` across all 5 cases in `tests/vorbis/test_vorbis_codec.cpp`.

---

## 3. CMake Integration Rules (`CMakeLists.txt`)

Follow the exact per-file compile option pattern already used for AVX2 so a single binary can safely run on ARM32 CPUs with or without NEON:

```cmake
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(AUDIO_IO_IS_ARM64 TRUE)
    # NEON is mandatory on AArch64 — no extra flag needed on GCC/Clang/MSVC
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_HAS_NEON=1 AUDIO_IO_HAS_NEON_RESAMPLER=1)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm|armv7)")
    set(AUDIO_IO_IS_ARM32 TRUE)
    # Isolate -mfpu=neon strictly to *_neon.{c,cpp} files!
    set_source_files_properties(
        src/flac/flac_simd_neon.cpp
        src/resampler/sinc_resampler_neon.cpp
        src/mp3/simd/mpeg_layer3_simd_neon.c
        PROPERTIES COMPILE_OPTIONS "-mfpu=neon"
    )
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_HAS_NEON=1 AUDIO_IO_HAS_NEON_RESAMPLER=1)
endif()
```

### Alignment & Portability Traps to Avoid
1. **32-bit ARM (`armv7l`):** Never use `float64x2_t` or `vaddvq_f32` (AArch64-only intrinsics!) without `#if defined(__aarch64__) || defined(_M_ARM64)`. Use `vpadd_f32` for horizontal reductions on ARM32.
2. **Unaligned Loads:** Always use `vld1q_f32` / `vst1q_f32` (safe for any alignment on ARMv7/AArch64; never cast unaligned `uint8_t*` directly to `float32x4_t*`).
3. **Strict Warnings:** Compile every new file with `-Wall -Wextra -Wpedantic -Werror`.

---

## 4. Mandatory ARM Verification Checklist Before Merge
- [ ] All 19 CTest targets pass on AArch64 (`ctest --output-on-failure`).
- [ ] Portable scalar-only build (`-DAUDIO_IO_ENABLE_SIMD=OFF`) compiles with 0 warnings and passes all 19 tests.
- [ ] ASan + UBSan run (`-fsanitize=address,undefined`) passes with 0 errors and 0 leaks.
- [ ] Benchmark report added comparing Scalar vs NEON on MP3 decode/encode, FLAC encode/decode, Sinc Resampler, and Vorbis IMDCT.
