// test_vorbis_codec.cpp - Clean-room Vorbis I decoder/encoder & FFmpeg differential validation
// Part of audio-io

#include <audio_io/vorbis.h>
#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>
#include <audio_io/audio_stream.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {

int gFailures = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " "      \
                      << (msg) << "\n";                                       \
            ++gFailures;                                                      \
        }                                                                     \
    } while (0)

constexpr double kPi = 3.14159265358979323846;

double computeRmsDiff(const std::vector<float>& a, const std::vector<float>& b) {
    const size_t n = std::min(a.size(), b.size());
    if (n == 0) return 1.0;
    double sumSq = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
        sumSq += d * d;
    }
    return std::sqrt(sumSq / static_cast<double>(n));
}

double computeSnrDb(const std::vector<float>& ref, const std::vector<float>& test) {
    const size_t n = std::min(ref.size(), test.size());
    if (n == 0) return -100.0;
    double sigSq = 0.0;
    double errSq = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double r = static_cast<double>(ref[i]);
        const double e = r - static_cast<double>(test[i]);
        sigSq += r * r;
        errSq += e * e;
    }
    if (errSq < 1e-18) return 120.0;
    return 10.0 * std::log10(sigSq / errSq);
}

std::vector<float> makeComplexTestSignal(size_t frames, int sampleRate, int channels) {
    std::vector<float> pcm(frames * static_cast<size_t>(channels), 0.0f);
    for (size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(sampleRate);
        // Multi-tone + gentle chirp + transient burst around t=0.5s
        double base = 0.30 * std::sin(2.0 * kPi * 440.0 * t)
                    + 0.20 * std::sin(2.0 * kPi * 1318.5 * t)
                    + 0.12 * std::sin(2.0 * kPi * 3520.0 * t);
        if (t >= 0.48 && t <= 0.50) {
            const double env = std::exp(-(t - 0.48) * 180.0);
            base += 0.35 * env * std::sin(2.0 * kPi * 6000.0 * t);
        }
        for (int c = 0; c < channels; ++c) {
            const double phaseShift = 0.35 * static_cast<double>(c);
            const double val = 0.9 * base + 0.08 * std::sin(2.0 * kPi * (550.0 + 110.0 * c) * t + phaseShift);
            pcm[i * static_cast<size_t>(channels) + static_cast<size_t>(c)] =
                static_cast<float>(std::clamp(val, -0.95, 0.95));
        }
    }
    return pcm;
}

bool hasFfmpeg() {
    return std::system("ffmpeg -version > /dev/null 2>&1") == 0;
}

void testNativeVorbisRoundtripAndStreaming() {
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "audio_io_vorbis_test";
    std::filesystem::create_directories(tmpDir);

    const int sr = 44100;
    const size_t frames = 44100; // 1.0 second
    for (int ch : {1, 2}) {
        auto pcm = makeComplexTestSignal(frames, sr, ch);
        audio_io::AudioMetadata meta;
        meta.title = ch == 1 ? "Mono Vorbis" : "Stereo Vorbis";
        meta.artist = "audio-io Clean-Room Encoder";
        meta.year = 2026;

        audio_io::AudioData inData;
        inData.format.sampleRateHz = sr;
        inData.format.channelCount = ch;
        inData.format.totalSampleFrames = static_cast<int64_t>(frames);
        inData.samples = pcm;

        const auto oggPath = tmpDir / (ch == 1 ? "roundtrip_mono.ogg" : "roundtrip_stereo.ogg");
        audio_io::AudioWriter writer;
        auto writeRes = writer.writeFile(oggPath, inData, 7, &meta);
        CHECK(writeRes.has_value() && *writeRes, "AudioWriter::writeFile .ogg succeeded");

        audio_io::AudioReader reader;
        auto fmtRes = reader.readFormat(oggPath);
        CHECK(fmtRes.has_value(), "AudioReader::readFormat .ogg succeeded");
        if (fmtRes) {
            CHECK(fmtRes->fileFormat == audio_io::FileFormat::OggVorbis,
                  "AudioReader detected FileFormat::OggVorbis");
            CHECK(fmtRes->sampleRateHz == sr, "Vorbis format sampleRateHz");
            CHECK(fmtRes->channelCount == ch, "Vorbis format channelCount");
            CHECK(fmtRes->totalSampleFrames == static_cast<int64_t>(frames), "Vorbis exact frame count");
        }

        auto metaRes = reader.readMetadata(oggPath);
        CHECK(metaRes.has_value(), "AudioReader::readMetadata .ogg succeeded");
        if (metaRes) {
            CHECK(metaRes->title == meta.title, "Vorbis metadata title");
            CHECK(metaRes->artist == meta.artist, "Vorbis metadata artist");
            CHECK(metaRes->year == 2026, "Vorbis metadata year");
        }

        auto decRes = reader.readFile(oggPath);
        CHECK(decRes.has_value(), "AudioReader::readFile .ogg succeeded");
        if (decRes) {
            CHECK(decRes->samples.size() == pcm.size(), "decoded sample count matches original");
            const double snr = computeSnrDb(pcm, decRes->samples);
            std::cout << "  [INFO] Native Vorbis roundtrip (" << ch << "ch, q=0.7): SNR = "
                      << std::fixed << std::setprecision(2) << snr << " dB\n";
            CHECK(snr > 20.0, "Native Vorbis roundtrip SNR > 20 dB");
        }

        // Test AudioStream streaming + seek on Ogg-Vorbis
        audio_io::AudioStream stream;
        auto openRes = stream.open(oggPath);
        CHECK(openRes.has_value() && *openRes, "AudioStream::open .ogg succeeded");
        std::vector<float> streamed;
        while (!stream.isEndOfStream()) {
            auto chunk = stream.readChunk();
            CHECK(chunk.has_value(), "AudioStream::readChunk .ogg succeeded");
            if (!chunk || chunk->empty()) break;
            streamed.insert(streamed.end(), chunk->begin(), chunk->end());
        }
        if (decRes) {
            CHECK(streamed.size() == decRes->samples.size(), "AudioStream .ogg decoded exact length");
            CHECK(computeRmsDiff(streamed, decRes->samples) < 1e-6, "AudioStream .ogg bit-matches AudioReader");
        }

        // Seek back to middle and verify exact match
        const int64_t seekFrame = 12345;
        auto seekRes = stream.seek(seekFrame);
        CHECK(seekRes.has_value() && *seekRes, "AudioStream::seek .ogg succeeded");
        auto afterSeek = stream.readChunk();
        CHECK(afterSeek.has_value() && !afterSeek->empty(), "AudioStream::readChunk after seek");
        if (decRes && afterSeek) {
            const size_t startSample = static_cast<size_t>(seekFrame) * static_cast<size_t>(ch);
            std::vector<float> slice(
                decRes->samples.begin() + static_cast<std::ptrdiff_t>(startSample),
                decRes->samples.begin() + static_cast<std::ptrdiff_t>(startSample + afterSeek->size()));
            CHECK(computeRmsDiff(*afterSeek, slice) < 1e-6, "AudioStream .ogg seek sample-accurate");
        }
        stream.close();
    }

    std::filesystem::remove_all(tmpDir);
}

void testFfmpegDifferentialDecodeAndEncode() {
    if (!hasFfmpeg()) {
        std::cout << "  [SKIP] ffmpeg not available in PATH.\n";
        return;
    }

    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "audio_io_vorbis_ffmpeg";
    std::filesystem::create_directories(tmpDir);

    // Part A: Decode FFmpeg libvorbis files (mono, stereo, 5.1; q=0, q=5, q=9) and compare RMS vs FFmpeg decode!
    struct Case { int ch; int sr; int q; const char* tag; };
    const std::vector<Case> cases = {
        {1, 44100, 5, "mono_44k_q5"},
        {2, 44100, 0, "stereo_44k_q0"},
        {2, 48000, 5, "stereo_48k_q5"},
        {2, 48000, 9, "stereo_48k_q9"},
        {6, 48000, 5, "surround51_48k_q5"}
    };

    audio_io::AudioWriter writer;
    audio_io::AudioReader reader;

    for (const auto& tc : cases) {
        const size_t frames = static_cast<size_t>(tc.sr); // 1 second
        auto srcPcm = makeComplexTestSignal(frames, tc.sr, tc.ch);

        audio_io::AudioData wavData;
        wavData.format.sampleRateHz = tc.sr;
        wavData.format.channelCount = tc.ch;
        wavData.format.totalSampleFrames = static_cast<int64_t>(frames);
        wavData.samples = srcPcm;

        const auto srcWav = tmpDir / (std::string(tc.tag) + "_src.wav");
        const auto libvorbisOgg = tmpDir / (std::string(tc.tag) + "_ref.ogg");
        const auto refDecodedWav = tmpDir / (std::string(tc.tag) + "_ref_dec.wav");

        CHECK(writer.writeFile(srcWav, wavData, 32).has_value(), "write float32 source WAV");

        const std::string encCmd =
            "ffmpeg -y -v error -i \"" + srcWav.string() +
            "\" -c:a libvorbis -q:a " + std::to_string(tc.q) +
            " \"" + libvorbisOgg.string() + "\"";
        CHECK(std::system(encCmd.c_str()) == 0, "ffmpeg libvorbis encode succeeded");

        const std::string decCmd =
            "ffmpeg -y -v error -i \"" + libvorbisOgg.string() +
            "\" -c:a pcm_f32le \"" + refDecodedWav.string() + "\"";
        CHECK(std::system(decCmd.c_str()) == 0, "ffmpeg libvorbis decode succeeded");

        auto refAudio = reader.readFile(refDecodedWav);
        auto ourAudio = reader.readFile(libvorbisOgg);
        CHECK(refAudio.has_value(), "read ffmpeg decoded WAV");
        CHECK(ourAudio.has_value(), "audio-io decode of ffmpeg libvorbis .ogg");
        if (refAudio && ourAudio) {
            CHECK(ourAudio->format.sampleRateHz == refAudio->format.sampleRateHz, "sample rate match vs ffmpeg");
            CHECK(ourAudio->format.channelCount == refAudio->format.channelCount, "channel count match vs ffmpeg");
            CHECK(ourAudio->format.totalSampleFrames == static_cast<int64_t>(frames),
                  "decoded frame count matches exact Ogg EOS granule");
            const double rms = computeRmsDiff(refAudio->samples, ourAudio->samples);
            std::cout << "  [DIFF] Decode " << tc.tag << " vs ffmpeg: RMS diff = "
                      << std::scientific << std::setprecision(3) << rms
                      << " (frames: ours=" << ourAudio->format.totalSampleFrames
                      << " ref=" << refAudio->format.totalSampleFrames << ")\n";
            CHECK(rms < 1e-4, "Vorbis decoder RMS diff vs ffmpeg < 1e-4");
        }
    }

    // Part B: Encode WAV with OUR clean-room Vorbis encoder -> decode with FFmpeg (strict error check!)
    for (int ch : {1, 2}) {
        for (float q : {0.1f, 0.5f, 0.85f}) {
            const int sr = 48000;
            const size_t frames = 96000; // 2.0 seconds
            auto srcPcm = makeComplexTestSignal(frames, sr, ch);

            audio_io::vorbis::VorbisEncodeOptions opts;
            opts.quality = q;

            audio_io::AudioMetadata meta;
            meta.title = "Clean-Room Interop";
            meta.artist = "audio-io";

            const auto t0 = std::chrono::steady_clock::now();
            auto encoded = writer.encodeVorbis(srcPcm.data(), static_cast<int64_t>(frames), sr, ch, opts, &meta);
            const auto t1 = std::chrono::steady_clock::now();
            CHECK(encoded.has_value(), "audio-io clean-room Vorbis encode succeeded");
            if (!encoded) continue;

            const auto ourOgg = tmpDir / ("our_ch" + std::to_string(ch) + "_q" + std::to_string(static_cast<int>(q * 100)) + ".ogg");
            const auto ffmpegDecWav = tmpDir / ("our_ch" + std::to_string(ch) + "_q" + std::to_string(static_cast<int>(q * 100)) + "_ff.wav");
            CHECK(writer.writeToFile(ourOgg, *encoded).has_value(), "write our .ogg to disk");

            // Strict FFmpeg decode & error check!
            const std::string verifyCmd =
                "ffmpeg -y -v error -i \"" + ourOgg.string() +
                "\" -c:a pcm_f32le \"" + ffmpegDecWav.string() + "\"";
            const int ffRc = std::system(verifyCmd.c_str());
            CHECK(ffRc == 0, "ffmpeg decoded our clean-room .ogg with exit code 0");

            auto ffAudio = reader.readFile(ffmpegDecWav);
            auto selfAudio = reader.readFile(ourOgg);
            if (ffAudio && selfAudio) {
                const double snrVsSrc = computeSnrDb(srcPcm, ffAudio->samples);
                const double rmsSelfVsFf = computeRmsDiff(ffAudio->samples, selfAudio->samples);
                const double kbps = (static_cast<double>(encoded->size()) * 8.0) / 2000.0;
                const double encSec = std::chrono::duration<double>(t1 - t0).count();
                const double xRt = encSec > 0.0 ? 2.0 / encSec : 0.0;
                std::cout << "  [ENC] ch=" << ch << " q=" << std::fixed << std::setprecision(2) << q
                          << " -> " << std::setprecision(1) << kbps << " kbps, "
                          << "FFmpeg-decoded SNR=" << std::setprecision(2) << snrVsSrc << " dB, "
                          << "self-vs-FFmpeg RMS=" << std::scientific << std::setprecision(2) << rmsSelfVsFf
                          << ", speed=" << std::fixed << std::setprecision(1) << xRt << "x RT\n";
                CHECK(rmsSelfVsFf < 1e-4, "our decoder agrees with ffmpeg on our encoded .ogg");
                CHECK(snrVsSrc > 15.0, "FFmpeg-decoded SNR > 15 dB");
            }
        }
    }

    std::filesystem::remove_all(tmpDir);
}

} // namespace

int main() {
    testNativeVorbisRoundtripAndStreaming();
    testFfmpegDifferentialDecodeAndEncode();

    if (gFailures == 0) {
        std::cout << "[PASS] All Vorbis codec & FFmpeg differential tests passed!\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " Vorbis codec test(s) failed.\n";
    return 1;
}
