#include "../../../src/resampler/sinc_resampler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace {

constexpr int kSampleRates[] = {
    8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
    64000, 88200, 96000, 176400, 192000
};

std::vector<float> make_signal(int sample_rate, size_t frames) {
    std::vector<float> samples(frames);
    for (size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / sample_rate;
        const double tone =
            0.55 * std::sin(2.0 * 3.14159265358979323846 * 997.0 * t) +
            0.2 * std::sin(2.0 * 3.14159265358979323846 * 311.0 * t);
        samples[i] = static_cast<float>(tone);
    }
    if (!samples.empty()) {
        samples[0] = 1.0f;
        samples.back() = -1.0f;
    }
    return samples;
}

bool valid_output(const std::vector<float>& output, size_t expected_frames) {
    return output.size() == expected_frames &&
        std::all_of(output.begin(), output.end(), [](float sample) {
            return std::isfinite(sample);
        });
}

bool check_rate_matrix() {
    const bool has_avx2 = audio_io::resampler::detail::resampler_avx2_available();
    const bool has_neon = audio_io::resampler::detail::resampler_neon_available();
    double maximum_difference = 0.0;

    for (const int source_rate : kSampleRates) {
        const size_t input_frames = static_cast<size_t>(source_rate / 10);
        const std::vector<float> input = make_signal(source_rate, input_frames);
        for (const int destination_rate : kSampleRates) {
            const size_t expected_frames = static_cast<size_t>(
                (static_cast<int64_t>(input_frames) * destination_rate +
                 source_rate - 1) / source_rate);
            const auto scalar =
                audio_io::resampler::detail::resample_mono_with_kernel(
                    input.data(), input.size(), source_rate, destination_rate,
                    audio_io::resampler::detail::ResamplerKernel::Scalar);
            if (!valid_output(scalar, expected_frames)) {
                std::cerr << "Scalar resampling failed for " << source_rate
                          << " -> " << destination_rate << " Hz.\n";
                return false;
            }

            const auto automatic = audio_io::resampler::resample_mono(
                input.data(), input.size(), source_rate, destination_rate);
            if (!valid_output(automatic, expected_frames)) {
                std::cerr << "Automatic resampling failed for " << source_rate
                          << " -> " << destination_rate << " Hz.\n";
                return false;
            }

            if (!has_avx2 && !has_neon) {
                for (size_t i = 0; i < scalar.size(); ++i) {
                    if (std::fabs(static_cast<double>(scalar[i]) -
                                  automatic[i]) > 2.0e-5) {
                        std::cerr << "Automatic kernel differs from Scalar for "
                                  << source_rate << " -> " << destination_rate
                                  << " Hz.\n";
                        return false;
                    }
                }
                continue;
            }

            const auto simd_kernel = has_avx2
                ? audio_io::resampler::detail::ResamplerKernel::AVX2
                : audio_io::resampler::detail::ResamplerKernel::NEON;
            const char* simd_name = has_avx2 ? "AVX2" : "NEON";
            const auto simd_out =
                audio_io::resampler::detail::resample_mono_with_kernel(
                    input.data(), input.size(), source_rate, destination_rate,
                    simd_kernel);
            if (!valid_output(simd_out, expected_frames)) {
                std::cerr << simd_name << " resampling failed for " << source_rate
                          << " -> " << destination_rate << " Hz.\n";
                return false;
            }

            for (size_t i = 0; i < simd_out.size(); ++i) {
                const double difference =
                    std::fabs(static_cast<double>(scalar[i]) - simd_out[i]);
                maximum_difference =
                    std::max(maximum_difference, difference);
                if (difference > 2.0e-5) {
                    std::cerr << simd_name << " differs from Scalar at " << source_rate
                              << " -> " << destination_rate << " Hz, sample "
                              << i << ": " << difference << '\n';
                    return false;
                }
            }
            for (size_t i = 0; i < simd_out.size(); ++i) {
                if (std::fabs(static_cast<double>(simd_out[i]) -
                              automatic[i]) > 2.0e-5) {
                    std::cerr << "Automatic kernel differs from " << simd_name << " for "
                              << source_rate << " -> " << destination_rate
                              << " Hz.\n";
                    return false;
                }
            }
        }
    }

    std::cout << "Validated all " << std::size(kSampleRates) * std::size(kSampleRates)
              << " standard-rate conversions; AVX2 "
              << (has_avx2 ? "available" : "unavailable")
              << ", NEON "
              << (has_neon ? "available" : "unavailable");
    if (has_avx2 || has_neon) {
        std::cout << ", maximum Scalar difference "
                  << maximum_difference;
    }
    std::cout << ".\n";
    return true;
}

bool check_invalid_input_bounds() {
    const float sample = 0.0f;
    const size_t oversizedFrames = std::numeric_limits<size_t>::max();
    if (!audio_io::resampler::resample_mono(
            &sample, oversizedFrames, 48000, 44100).empty() ||
        !audio_io::resampler::resample_mono(
            nullptr, 1, 48000, 44100).empty() ||
        !audio_io::resampler::stereo_to_mono(
            &sample, oversizedFrames).empty() ||
        !audio_io::resampler::mono_to_stereo(
            &sample, oversizedFrames).empty()) {
        std::cerr << "Resampler accepted invalid or oversized input.\n";
        return false;
    }
    std::cout << "Resampler input bounds passed.\n";
    return true;
}

bool check_streaming_equivalence() {
    struct Case {
        int source_rate;
        int destination_rate;
        size_t channels;
        size_t input_frames;
    };
    const Case cases[] = {
        {48000, 44100, 1, 257},
        {44100, 48000, 2, 1025},
        {48000, 16000, 6, 8193},
        {8000, 48000, 2, 257}
    };
    const size_t chunk_sizes[] = {1, 7, 31, 64, 257};
    using Kernel = audio_io::resampler::detail::ResamplerKernel;

    for (const Case& test : cases) {
        std::vector<float> input(test.input_frames * test.channels);
        for (size_t frame = 0; frame < test.input_frames; ++frame) {
            for (size_t channel = 0; channel < test.channels; ++channel) {
                input[frame * test.channels + channel] =
                    static_cast<float>(
                        std::sin((frame + 1) * (channel + 3) * 0.013));
            }
        }

        std::vector<std::vector<float>> expected(test.channels);
        for (size_t channel = 0; channel < test.channels; ++channel) {
            std::vector<float> mono(test.input_frames);
            for (size_t frame = 0; frame < test.input_frames; ++frame) {
                mono[frame] = input[frame * test.channels + channel];
            }
            expected[channel] =
                audio_io::resampler::detail::resample_mono_with_kernel(
                    mono.data(), mono.size(), test.source_rate,
                    test.destination_rate, Kernel::Scalar);
        }

        audio_io::resampler::StreamingSincResampler streaming(
            test.source_rate, test.destination_rate, test.channels);
        if (!streaming.isValid()) {
            std::cerr << "Streaming resampler rejected " << test.source_rate
                      << " -> " << test.destination_rate << " Hz.\n";
            return false;
        }

        std::vector<float> actual;
        size_t input_offset = 0;
        size_t chunk_index = 0;
        while (input_offset < test.input_frames) {
            const size_t frames = std::min(
                chunk_sizes[chunk_index % std::size(chunk_sizes)],
                test.input_frames - input_offset);
            const bool final_chunk =
                input_offset + frames == test.input_frames;
            const auto converted = streaming.process(
                input.data() + input_offset * test.channels,
                frames, final_chunk);
            actual.insert(actual.end(), converted.begin(), converted.end());
            input_offset += frames;
            ++chunk_index;
        }

        size_t expected_frames = expected.front().size();
        if (actual.size() != expected_frames * test.channels) {
            std::cerr << "Streaming resampler returned the wrong frame count "
                      << "for " << test.source_rate << " -> "
                      << test.destination_rate << " Hz.\n";
            return false;
        }
        for (size_t frame = 0; frame < expected_frames; ++frame) {
            for (size_t channel = 0; channel < test.channels; ++channel) {
                const double difference = std::fabs(
                    static_cast<double>(
                        actual[frame * test.channels + channel]) -
                    expected[channel][frame]);
                if (difference > 2.0e-5) {
                    std::cerr << "Streaming resampler differs from batch "
                              << "output for " << test.source_rate << " -> "
                              << test.destination_rate << " Hz at frame "
                              << frame << ", channel " << channel << ".\n";
                    return false;
                }
            }
        }
    }

    std::cout << "Streaming output matches batch resampling across chunk "
                 "boundaries and channel counts.\n";
    return true;
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

bool run_benchmark() {
    const bool has_avx2 = audio_io::resampler::detail::resampler_avx2_available();
    const bool has_neon = audio_io::resampler::detail::resampler_neon_available();
    if (!has_avx2 && !has_neon) {
        std::cout << "AVX2/NEON unavailable; benchmark skipped.\n";
        return true;
    }

    constexpr int source_rate = 48000;
    constexpr int destination_rate = 44100;
    constexpr size_t input_frames = source_rate * 10u;
    constexpr int repetitions = 7;
    const auto input = make_signal(source_rate, input_frames);
    using Kernel = audio_io::resampler::detail::ResamplerKernel;
    const Kernel simd_kernel = has_avx2 ? Kernel::AVX2 : Kernel::NEON;
    const char* simd_label = has_avx2 ? "AVX2:  " : "NEON:  ";

    std::vector<double> scalar_times;
    std::vector<double> simd_times;
    scalar_times.reserve(repetitions);
    simd_times.reserve(repetitions);

    for (int i = 0; i < repetitions; ++i) {
        for (const Kernel kernel : {Kernel::Scalar, simd_kernel}) {
            const auto start = std::chrono::steady_clock::now();
            const auto output =
                audio_io::resampler::detail::resample_mono_with_kernel(
                    input.data(), input.size(), source_rate, destination_rate,
                    kernel);
            const auto elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - start).count();
            if (output.empty()) {
                std::cerr << "Benchmark resampling returned no output.\n";
                return false;
            }
            if (kernel == Kernel::Scalar) {
                scalar_times.push_back(elapsed);
            } else {
                simd_times.push_back(elapsed);
            }
        }
    }

    const double scalar_median = median(scalar_times);
    const double simd_median = median(simd_times);
    std::cout << "48 kHz -> 44.1 kHz, 10 s input, median of "
              << repetitions << " runs:\n"
              << "  Scalar: " << scalar_median << " s\n"
              << "  " << simd_label << " " << simd_median << " s\n"
              << "  Speedup: " << scalar_median / simd_median << "x\n";
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (!check_invalid_input_bounds()) {
        return 1;
    }
    if (!check_rate_matrix()) {
        return 1;
    }
    if (!check_streaming_equivalence()) {
        return 1;
    }
    if (argc > 1 && std::string(argv[1]) == "--benchmark") {
        return run_benchmark() ? 0 : 1;
    }
    return 0;
}
