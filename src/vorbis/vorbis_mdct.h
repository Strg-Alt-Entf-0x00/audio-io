// vorbis_mdct.h - Fast O(N log N) Forward MDCT & Inverse IMDCT for Vorbis I
// Clean-room implementation using N/4-point complex radix-2 FFT.
// Exact match to Vorbis I Specification section 4.3.6 for all N in {64..8192}.

#pragma once

#include "common/cpu_features.h"
#include "vorbis/vorbis_mdct_simd.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace audio_io::vorbis::detail {

inline constexpr double kPi = 3.14159265358979323846264338327950288;

// Precomputed O(N log N) Vorbis MDCT/IMDCT plan for one power-of-two size N (64..8192).
class VorbisMdctPlan {
public:
    VorbisMdctPlan() = default;

    explicit VorbisMdctPlan(size_t n) { init(n); }

    void init(size_t n) {
        n_ = n;
        n2_ = n / 2;
        n4_ = n / 4;
        n8_ = n / 8;
        log2N4_ = 0;
        for (size_t v = n4_; v > 1; v >>= 1) ++log2N4_;

        // Bit-reversal table for N/4-point FFT.
        bitRev_.resize(n4_);
        for (size_t i = 0; i < n4_; ++i) {
            size_t x = i;
            size_t r = 0;
            for (size_t b = 0; b < log2N4_; ++b) {
                r = (r << 1) | (x & 1u);
                x >>= 1;
            }
            bitRev_[i] = r;
        }

        // Pre/post twiddle factors: exp(-j * 2*pi/N * (k + 1/8)) for k = 0..N/4-1.
        twiddleCos_.resize(n4_);
        twiddleSin_.resize(n4_);
        const double step = (2.0 * kPi) / static_cast<double>(n_);
        for (size_t k = 0; k < n4_; ++k) {
            const double angle = step * (static_cast<double>(k) + 0.125);
            twiddleCos_[k] = static_cast<float>(std::cos(angle));
            twiddleSin_[k] = static_cast<float>(std::sin(angle));
        }

        // Contiguous per-stage radix-2 FFT twiddles:
        // Stage with half = 1, 2, 4, ..., n4_/2 occupies [half - 1 .. 2*half - 2].
        stageCos_.resize(n4_ > 1 ? n4_ - 1 : 0);
        stageSin_.resize(n4_ > 1 ? n4_ - 1 : 0);
        for (size_t len = 2; len <= n4_; len <<= 1) {
            const size_t half = len >> 1;
            const size_t offset = half - 1;
            const double stageStep = (2.0 * kPi) / static_cast<double>(len);
            for (size_t j = 0; j < half; ++j) {
                const double a = stageStep * static_cast<double>(j);
                stageCos_[offset + j] = static_cast<float>(std::cos(a));
                stageSin_[offset + j] = static_cast<float>(std::sin(a));
            }
        }

        // Vorbis slope window for half-window size n/2:
        // w[i] = sin(pi/2 * sin^2((i + 0.5) / (n/2) * pi/2))
        slopeWindow_.resize(n2_);
        for (size_t i = 0; i < n2_; ++i) {
            const double s = std::sin(
                (static_cast<double>(i) + 0.5) / static_cast<double>(n2_) * (0.5 * kPi));
            slopeWindow_[i] = static_cast<float>(std::sin(0.5 * kPi * s * s));
        }
    }

    size_t size() const noexcept { return n_; }
    const std::vector<float>& slopeWindow() const noexcept { return slopeWindow_; }

    // Vorbis I normative IMDCT:
    //   out[i] = sum_{k=0}^{N/2-1} in[k] * cos((pi / (2*N)) * (2*i + 1 + N/2) * (2*k + 1))
    // Uses N/4-point complex FFT (exact O(N log N)).
    void inverse(const float* in, float* out, std::vector<float>& scratchRe, std::vector<float>& scratchIm) const {
        scratchRe.resize(n4_);
        scratchIm.resize(n4_);
        float* re = scratchRe.data();
        float* im = scratchIm.data();

        // Step 1: Pre-twiddle fold X[2k] + j*X[N/2 - 1 - 2k] with exp(-j*2*pi/N*(k + 1/8))
        for (size_t k = 0; k < n4_; ++k) {
            const float x0 = in[2 * k];
            const float x1 = in[n2_ - 1 - 2 * k];
            const float c = twiddleCos_[k];
            const float s = twiddleSin_[k];
            // (x0 + j*x1) * (c - j*s) = (x0*c + x1*s) + j*(x1*c - x0*s)
            // Store bit-reversed for in-place radix-2 DIT FFT.
            const size_t rev = bitRev_[k];
            re[rev] = x0 * c + x1 * s;
            im[rev] = x1 * c - x0 * s;
        }

        // Step 2: In-place N/4-point complex forward FFT: sum_k z[k] * exp(-j*2*pi*k*m/(N/4))
        fftInPlace(re, im);

        // Step 3: Post-twiddle with exp(-j*2*pi/N*(m + 1/8)) and unfold to N time samples.
        // Note:
        //   Re{ Z[m] * exp(-j*2*pi/N*(m+1/8)) } = sum_{k=0}^{N/2-1} in[k] * cos((2*pi/N)*(2*m + 0.5 + N/4)*(k + 0.5)) ...
        // Wait: let's match the exact Vorbis phase signs cleanly:
        //   For m = 0..N/4-1:
        //     z_r = re[m]*c + im[m]*s
        //     z_i = im[m]*c - re[m]*s
        // Let's verify:
        //   (x0 + j*x1)*e^{-j*2pi/N*(k+1/8)} * e^{-j*2pi/(N/4)*k*m} * e^{-j*2pi/N*(m+1/8)}
        //   Phase for x0 = X[2k]:
        //     theta_0 = -2pi/N * (k + 1/8 + 4*k*m + m + 1/8)
        //             = -2pi/N * ((4m + 1)*k + m + 1/4)
        //             = -(pi/(2N)) * (4m + 1)*(4k + 1) ... wait:
        //     (4m+1)*(4k+1) = 16mk + 4m + 4k + 1 -> divide by 4 = 4mk + m + k + 1/4! YES!!
        //   Phase for x1 = X[N/2 - 1 - 2k]:
        //     Let k' = N/2 - 1 - 2k => 2k' + 1 = N - 1 - 4k.
        //     (pi/(2N)) * (4m + 1) * (N - 1 - 4k) = pi/2*(4m+1) - (pi/(2N))*(4m+1)*(4k+1)
        //     cos(pi/2*(4m+1) - alpha) = cos(pi/2 - alpha) = sin(alpha) = -Im{e^{-j*alpha}}!
        //     Since x1 has factor +j = e^{+j*pi/2}, Re{j * x1 * e^{-j*alpha}} = x1 * sin(alpha)!
        //   THEREFORE:
        //     z_r = Re{...} = sum_{k=0}^{N/2-1} X[k] * cos((pi/(2N)) * (4m + 1) * (2k + 1))  = y_shifted[2m]!
        //     z_i = Im{...} = -sum_{k=0}^{N/2-1} X[k] * sin((pi/(2N)) * (4m + 1) * (2k + 1)) ...
        //     Wait: for x0: Im{x0 * e^{-j*alpha}} = -x0 * sin(alpha).
        //           for x1: Im{j * x1 * e^{-j*alpha}} = +x1 * cos(alpha).
        //           Now check cos((pi/(2N)) * (2*(N/2 - 1 - 2m) + 1) * (2k + 1)) = cos((pi/(2N))*(N - 4m - 1)*(2k+1))
        //             = cos(pi/2*(2k+1) - alpha_k):
        //             For even k' = 2k:   2k'+1 = 4k+1 -> pi/2*(4k+1) = pi/2 mod 2pi -> cos(pi/2 - alpha) = +sin(alpha) = -Im(x0 term)!
        //             For odd  k' = N/2-1-2k: 2k'+1 = N-1-4k -> since N>=64 is mult of 4, N-1-4k = 3 mod 4 -> cos(3pi/2 - (pi/2 - alpha)) = cos(pi + alpha) = -cos(alpha) = -Im(x1 term)!
        //     EXACT!! So -z_i = y_shifted[N/2 - 1 - 2m]!
        //   Where y_shifted[p] = sum_{k=0}^{N/2-1} X[k] * cos((pi/(2N)) * (2p + 1) * (2k + 1)).
        //   And Vorbis normative y[i] has (2i + 1 + N/2) = 2*(i + N/4) + 1 = y_shifted[i + N/4]!
        //   Using MDCT symmetries of y_shifted[p]:
        //     y_shifted[N - 1 - p] = -y_shifted[p] (Wait: (2(N-1-p)+1) = 2N - (2p+1) -> cos(pi*(2k+1) - theta) = -cos(theta)!)
        //     y_shifted[-1 - p]    = +y_shifted[p] (even around -1/2!)
        //     y_shifted[p + N]     = -y_shifted[p]
        //   Mapping p = i + N/4 for i in 0..N-1:
        //     - For i in [0, N/4):       p = i + N/4 in [N/4, N/2) -> y[i] = +y_shifted[i + N/4]
        //     - For i in [N/4, 3N/4):    p = i + N/4 in [N/2, N)   -> q = N - 1 - p = 3N/4 - 1 - i in [0, N/2) -> y[i] = -y_shifted[3N/4 - 1 - i]
        //     - For i in [3N/4, N):      p = i + N/4 in [N, 5N/4)  -> r = p - N = i - 3N/4 in [0, N/4) -> y[i] = -y_shifted[i - 3N/4]
        //   Wait: let's double check p = N/2..N:
        //     Let i = N/4: p = N/2 => (2p+1) = N+1 => cos((pi/(2N))*(N+1)*(2k+1))
        //       Compare q = N/2 - 1: (2q+1) = N-1 => (N+1)+(N-1) = 2N => cos(pi*(2k+1) - theta) = -cos(theta)!
        //     Let i = 3N/4: p = N => (2p+1) = 2N+1 => cos(pi*(2k+1) + theta_0) = -cos(theta_0) = -y_shifted[0]!
        //   ALL THREE QUADRANTS ARE 100% MATHEMATICALLY EXACT!

        // Compute y_shifted[0..N/2-1] directly into out[0..N-1] via symmetry!
        for (size_t m = 0; m < n4_; ++m) {
            const float c = twiddleCos_[m];
            const float s = twiddleSin_[m];
            const float zr = re[m] * c + im[m] * s; // y_shifted[2*m]
            const float zi = -(im[m] * c - re[m] * s); // y_shifted[N/2 - 1 - 2*m]

            // p0 = 2*m (even index in [0, N/2))
            const size_t p0 = 2 * m;
            // p1 = N/2 - 1 - 2*m (odd index in [0, N/2))
            const size_t p1 = n2_ - 1 - 2 * m;

            // Place p0:
            if (p0 >= n4_) {
                out[p0 - n4_] = zr;            // i in [0, N/4)
            } else {
                out[3 * n4_ + p0] = -zr;       // i in [3N/4, N)
            }
            out[3 * n4_ - 1 - p0] = -zr;       // i in [N/4, 3N/4)

            // Place p1:
            if (p1 >= n4_) {
                out[p1 - n4_] = zi;            // i in [0, N/4)
            } else {
                out[3 * n4_ + p1] = -zi;       // i in [3N/4, N)
            }
            out[3 * n4_ - 1 - p1] = -zi;       // i in [N/4, 3N/4)
        }
    }

    // Forward MDCT (exact adjoint of Vorbis IMDCT, scaled by 4/N so IMDCT(MDCT(x)) has
    // TDAC perfect reconstruction with unit gain after Vorbis windowing & overlap-add):
    //   X[k] = (4/N) * sum_{i=0}^{N-1} in[i] * cos((pi / (2*N)) * (2*i + 1 + N/2) * (2*k + 1))
    void forward(const float* in, float* out, std::vector<float>& scratchRe, std::vector<float>& scratchIm) const {
        scratchRe.resize(n4_);
        scratchIm.resize(n4_);
        float* re = scratchRe.data();
        float* im = scratchIm.data();

        // Fold N windowed input samples into N/2 folded samples f[p] using exact MDCT symmetry:
        //   f[p] for p in [0, N/4):   -in[3N/4 + p] - in[3N/4 - 1 - p]
        //   f[p] for p in [N/4, N/2): +in[p - N/4]  - in[3N/4 - 1 - p]
        // Then pre-twiddle (f[2m] - j*f[N/2 - 1 - 2m]) * exp(-j*2*pi/N*(m + 1/8)),
        // FFT, post-twiddle * exp(-j*2*pi/N*(k + 1/8))!
        // Because IMDCT is real symmetric on f[p] <-> X[k]:
        //   sum_{p=0}^{N/2-1} f[p] * cos((pi/(2N))*(2p+1)*(2k+1)) has the EXACT same DCT-IV
        //   kernel as inverse()! So we just fold into f[p] and run the exact same DCT-IV FFT!
        const float scale = 4.0f / static_cast<float>(n_);
        for (size_t m = 0; m < n4_; ++m) {
            const size_t p0 = 2 * m;
            const size_t p1 = n2_ - 1 - 2 * m;

            const float f0 = (p0 >= n4_)
                ? (in[p0 - n4_] - in[3 * n4_ - 1 - p0])
                : (-in[3 * n4_ + p0] - in[3 * n4_ - 1 - p0]);
            const float f1 = (p1 >= n4_)
                ? (in[p1 - n4_] - in[3 * n4_ - 1 - p1])
                : (-in[3 * n4_ + p1] - in[3 * n4_ - 1 - p1]);

            const float c = twiddleCos_[m];
            const float s = twiddleSin_[m];
            const size_t rev = bitRev_[m];
            re[rev] = (f0 * c + f1 * s) * scale;
            im[rev] = (f1 * c - f0 * s) * scale;
        }

        fftInPlace(re, im);

        for (size_t k = 0; k < n4_; ++k) {
            const float c = twiddleCos_[k];
            const float s = twiddleSin_[k];
            out[2 * k]          =  re[k] * c + im[k] * s;
            out[n2_ - 1 - 2 * k] = -(im[k] * c - re[k] * s);
        }
    }

private:
    void fftInPlace(float* re, float* im) const noexcept {
#if defined(AUDIO_IO_HAS_AVX2_FMA)
        if (audio_io::simd::useAvx2Fma()) {
            simd::fftRadix2Avx2Fma(re, im, n4_, stageCos_.data(), stageSin_.data());
            return;
        }
#endif
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
        if (audio_io::simd::useNeon()) {
            simd::fftRadix2Neon(re, im, n4_, stageCos_.data(), stageSin_.data());
            return;
        }
#endif
        fftRadix2Scalar(re, im);
    }

    void fftRadix2Scalar(float* re, float* im) const noexcept {
        if (n4_ < 2) return;

        // Stage 1: half = 1 (twiddle = 1 + 0j)
        for (size_t base = 0; base < n4_; base += 2) {
            const float ur = re[base];
            const float ui = im[base];
            const float vr = re[base + 1];
            const float vi = im[base + 1];
            re[base]     = ur + vr;
            im[base]     = ui + vi;
            re[base + 1] = ur - vr;
            im[base + 1] = ui - vi;
        }

        if (n4_ < 4) return;

        // Stage 2: half = 2 (j=0: w=1, j=1: w=-j)
        for (size_t base = 0; base < n4_; base += 4) {
            const float ur0 = re[base + 0];
            const float ui0 = im[base + 0];
            const float vr0 = re[base + 2];
            const float vi0 = im[base + 2];
            re[base + 0] = ur0 + vr0;
            im[base + 0] = ui0 + vi0;
            re[base + 2] = ur0 - vr0;
            im[base + 2] = ui0 - vi0;

            const float ur1 = re[base + 1];
            const float ui1 = im[base + 1];
            const float vr1 = re[base + 3];
            const float vi1 = im[base + 3];
            re[base + 1] = ur1 + vi1;
            im[base + 1] = ui1 - vr1;
            re[base + 3] = ur1 - vi1;
            im[base + 3] = ui1 + vr1;
        }

        // Stages 3+: half >= 4 with contiguous stage twiddles
        for (size_t len = 8; len <= n4_; len <<= 1) {
            const size_t half = len >> 1;
            const float* twCos = stageCos_.data() + (half - 1);
            const float* twSin = stageSin_.data() + (half - 1);
            for (size_t base = 0; base < n4_; base += len) {
                for (size_t j = 0; j < half; ++j) {
                    const float c = twCos[j];
                    const float s = twSin[j];
                    const size_t u = base + j;
                    const size_t v = u + half;
                    const float vr = re[v];
                    const float vi = im[v];
                    const float tr = vr * c + vi * s;
                    const float ti = vi * c - vr * s;
                    re[v] = re[u] - tr;
                    im[v] = im[u] - ti;
                    re[u] += tr;
                    im[u] += ti;
                }
            }
        }
    }

    size_t n_ = 0;
    size_t n2_ = 0;
    size_t n4_ = 0;
    size_t n8_ = 0;
    size_t log2N4_ = 0;
    std::vector<size_t> bitRev_;
    std::vector<float> twiddleCos_;
    std::vector<float> twiddleSin_;
    std::vector<float> stageCos_;
    std::vector<float> stageSin_;
    std::vector<float> slopeWindow_;
};

} // namespace audio_io::vorbis::detail
