// sinc_resampler.h - High-quality Windowed-Sinc audio resampler (internal)
// Part of audio-io-1.0.0
//
// Algorithm: Windowed-Sinc convolution with Kaiser window (beta=10.0, ~100dB
// stopband attenuation, unity-normalized polyphase bank).
// No external dependencies. Sample-rate conversion supports reduced
// upsampling factors up to 4096.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace audio_io {
namespace resampler {

namespace detail {

struct PolyphaseTable;

enum class ResamplerKernel {
    Scalar,
    AVX2,
    NEON
};

bool resampler_avx2_available();
bool resampler_neon_available();

std::vector<float> resample_mono_with_kernel(
    const float* input,
    size_t input_frames,
    int src_rate_hz,
    int dst_rate_hz,
    ResamplerKernel kernel
);

} // namespace detail

// Resample a mono float PCM buffer from src_rate to dst_rate.
// Input:  samples normalized to [-1.0, 1.0]
// Output: resampled samples normalized to [-1.0, 1.0]
// If src_rate == dst_rate, returns a copy of the input.
std::vector<float> resample_mono(
    const float* input,
    size_t       input_frames,
    int          src_rate_hz,
    int          dst_rate_hz
);

class StreamingSincResampler {
public:
    StreamingSincResampler(
        int src_rate_hz, int dst_rate_hz, size_t channel_count);

    bool isValid() const;
    size_t recommendedInputFrames(size_t output_frames) const;
    std::vector<float> process(
        const float* interleaved_input,
        size_t input_frames,
        bool end_of_input);
    // Re-position the resampler to resume bit-exactly at target_output_frame.
    // Returns the source frame index that the caller must seek the input to
    // before feeding subsequent source chunks.
    uint64_t seekToOutputFrame(uint64_t target_output_frame);
    void reset();

private:
    int upsample_factor_ = 0;
    int downsample_factor_ = 0;
    size_t channel_count_ = 0;
    uint64_t total_input_frames_ = 0;
    uint64_t next_output_frame_ = 0;
    uint64_t physical_origin_ = 0;
    bool finished_ = false;
    bool use_avx2_ = false;
    bool use_neon_ = false;
    std::vector<float> input_buffer_;
    std::shared_ptr<const detail::PolyphaseTable> polyphase_table_;
};

// Mix interleaved stereo to mono by averaging left/right channels.
// Input:  interleaved stereo samples (L, R, L, R, ...)
// Output: mono samples (average of L+R)
std::vector<float> stereo_to_mono(
    const float* input,
    size_t       input_frames   // number of stereo frames (total samples / 2)
);

// Duplicate mono to interleaved stereo.
// Output size = input_frames * 2
std::vector<float> mono_to_stereo(
    const float* input,
    size_t       input_frames
);

} // namespace resampler
} // namespace audio_io
