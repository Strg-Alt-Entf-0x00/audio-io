#include <audio_io/audio_reader.h>
#include <audio_io/audio_transcoder.h>
#include <audio_io/audio_writer.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

namespace {

void printUsage() {
    std::cout
        << "audio-io-cli - Convert between supported audio formats\n\n"
        << "Usage:\n"
        << "  audio-io-cli convert <input> <output> [options]\n"
        << "  audio-io-cli --help\n\n"
        << "Options:\n"
        << "  --quality <value>      MP3 CBR bitrate (kbps), WAV bit depth (16/24/32),\n"
        << "                         or FLAC bit depth (4-32)\n"
        << "  --vbr <0-9>            Encode MP3 in VBR mode (0=highest, 9=smallest)\n"
        << "  --flac-level <0-8>     FLAC compression level (0=fastest, 5=default, 8=best)\n"
        << "  --vorbis-quality <q>   Ogg-Vorbis quality (-0.1 to 1.0, default 0.5)\n"
        << "  --rate <Hz>            Resample output to target sample rate\n"
        << "  --channels <1|2>       Convert channels (stereo<->mono or surround downmix)\n"
        << "  --overwrite            Overwrite output file if it already exists\n\n"
        << "Formats are selected from file extensions:\n"
        << "  WAV: .wav, .wave\n"
        << "  MP3: .mp3\n"
        << "  FLAC: .flac (native), .oga (Ogg-FLAC)\n"
        << "  Vorbis: .ogg (Ogg-Vorbis)\n";
}

bool samePath(const std::filesystem::path& left,
              const std::filesystem::path& right) {
    std::error_code error;
    if (std::filesystem::exists(right, error) && !error) {
        const bool equivalent = std::filesystem::equivalent(left, right, error);
        if (!error) return equivalent;
    }

    error.clear();
    const auto absoluteLeft = std::filesystem::absolute(left, error).lexically_normal();
    if (error) return false;
    const auto absoluteRight = std::filesystem::absolute(right, error).lexically_normal();
    return !error && absoluteLeft == absoluteRight;
}

std::string lowercaseExt(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    if (!ext.empty() && ext[0] == '.') ext.erase(ext.begin());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

struct ConvertOptions {
    bool hasQuality = false;
    int quality = 0;
    bool hasVbr = false;
    int vbrQuality = 4;
    bool hasFlacLevel = false;
    int flacLevel = audio_io::flac::kFlacDefaultCompressionLevel;
    bool hasVorbisQuality = false;
    float vorbisQuality = 0.5f;
    int targetRate = 0;
    int targetChannels = 0;
    bool overwrite = false;
};

int convertFile(const std::filesystem::path& inputPath,
                const std::filesystem::path& outputPath,
                const ConvertOptions& opts) {
    if (samePath(inputPath, outputPath)) {
        std::cerr << "Input and output refer to the same file.\n";
        return 2;
    }

    std::error_code error;
    if (!opts.overwrite && std::filesystem::exists(outputPath, error)) {
        std::cerr << "Output file already exists. Use --overwrite to replace it.\n";
        return 2;
    }
    if (error) {
        std::cerr << "Could not check the output path: " << error.message() << '\n';
        return 2;
    }

    const std::string ext = lowercaseExt(outputPath);
    if (opts.hasVbr && ext != "mp3") {
        std::cerr << "--vbr is only supported for .mp3 outputs.\n";
        return 2;
    }
    if (opts.hasFlacLevel && ext != "flac" && ext != "oga" && ext != "ogg") {
        std::cerr << "--flac-level is only supported for .flac/.oga/.ogg outputs.\n";
        return 2;
    }
    if (opts.hasVorbisQuality && ext != "ogg") {
        std::cerr << "--vorbis-quality is only supported for .ogg outputs.\n";
        return 2;
    }

    // Standard formats stream in O(1) memory through AudioTranscoder.
    const bool isOggFlacViaOggExt = (opts.hasFlacLevel && ext == "ogg");
    if (!isOggFlacViaOggExt &&
        (ext == "wav" || ext == "wave" || ext == "mp3" ||
         ext == "flac" || ext == "oga" || ext == "ogg")) {
        audio_io::AudioTranscodeRequest req;
        req.sourcePath = inputPath;
        req.destinationPath = outputPath;
        req.options.existingOutputPolicy = opts.overwrite
            ? audio_io::ExistingOutputPolicy::Replace
            : audio_io::ExistingOutputPolicy::FailIfExists;
        req.options.targetSampleRateHz = opts.targetRate;
        req.options.targetChannelCount = opts.targetChannels;
        req.options.preserveMetadata = true;

        if (ext == "wav" || ext == "wave") {
            req.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Wav;
            req.options.wavBitDepth = opts.hasQuality ? opts.quality : 16;
        } else if (ext == "mp3") {
            req.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Mp3;
            if (opts.hasVbr) {
                req.options.mp3.rateMode = audio_io::Mp3RateMode::VariableBitrate;
                req.options.mp3.vbrQuality = opts.vbrQuality;
                if (opts.hasQuality) req.options.mp3.bitrateKbps = opts.quality;
            } else if (opts.hasQuality) {
                req.options.mp3.bitrateKbps = opts.quality;
            }
        } else if (ext == "flac") {
            req.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Flac;
            req.options.flac.container = audio_io::flac::FlacContainer::Native;
            req.options.flac.compressionLevel = opts.flacLevel;
            req.options.flacBitDepth = opts.hasQuality ? opts.quality : 16;
        } else if (ext == "oga") {
            req.options.outputFormat = audio_io::AudioTranscodeOutputFormat::OggFlac;
            req.options.flac.container = audio_io::flac::FlacContainer::Ogg;
            req.options.flac.compressionLevel = opts.flacLevel;
            req.options.flacBitDepth = opts.hasQuality ? opts.quality : 16;
        } else {
            req.options.outputFormat = audio_io::AudioTranscodeOutputFormat::OggVorbis;
            req.options.vorbis.quality = opts.vorbisQuality;
            if (opts.hasQuality && opts.quality >= 32) {
                req.options.vorbis.targetBitrateKbps = opts.quality;
            }
        }

        audio_io::AudioTranscoder transcoder;
        const auto res = transcoder.transcode(req);
        if (res.status != audio_io::AudioTranscodeStatus::Succeeded) {
            std::cerr << "Conversion failed: " << res.message << '\n';
            return 1;
        }
        std::cout << "Conversion completed.\n";
        return 0;
    }

    // Legacy fallback (e.g., explicit Ogg-FLAC with .ogg extension or other extensions)
    audio_io::AudioReader reader;
    audio_io::ReadOptions readOpts;
    readOpts.targetSampleRateHz = opts.targetRate;
    readOpts.targetChannelCount = opts.targetChannels;
    auto audio = reader.readFile(inputPath, readOpts);
    if (!audio) {
        std::cerr << "Could not read input: " << audio.error().message << '\n';
        return 1;
    }

    auto metadata = reader.readMetadata(inputPath);
    if (!metadata) {
        std::cerr << "Could not read input metadata: "
                  << metadata.error().message << '\n';
        return 1;
    }

    audio_io::AudioWriter writer;
    if (isOggFlacViaOggExt) {
        audio_io::flac::FlacEncodeOptions flacOpts;
        flacOpts.container = audio_io::flac::FlacContainer::Ogg;
        flacOpts.compressionLevel = opts.flacLevel;
        const int bitDepth = opts.hasQuality ? opts.quality : 16;
        auto encoded = writer.encodeFlac(*audio, bitDepth, &*metadata, flacOpts);
        if (!encoded) {
            std::cerr << "Could not encode FLAC: " << encoded.error().message << '\n';
            return 1;
        }
        auto saved = writer.writeToFile(outputPath, *encoded);
        if (!saved) {
            std::cerr << "Could not write output: " << saved.error().message << '\n';
            return 1;
        }
    } else {
        auto written = opts.hasQuality
            ? writer.writeFile(outputPath, *audio, opts.quality, &*metadata)
            : writer.writeFile(outputPath, *audio, &*metadata);
        if (!written || !*written) {
            std::cerr << "Could not write output: "
                      << (written ? std::string("The writer did not confirm output creation.") : written.error().message)
                      << '\n';
            return 1;
        }
    }

    std::cout << "Conversion completed.\n";
    return 0;
}

template <typename Char>
bool parseNonNegativeInt(std::basic_string_view<Char> value, int& out) {
    if (value.empty()) return false;
    std::string asciiValue;
    asciiValue.reserve(value.size());
    for (Char character : value) {
        if (character < static_cast<Char>('0') ||
            character > static_cast<Char>('9')) {
            return false;
        }
        asciiValue.push_back(static_cast<char>(character));
    }
    int parsed = 0;
    const auto result = std::from_chars(
        asciiValue.data(), asciiValue.data() + asciiValue.size(), parsed);
    if (result.ec != std::errc{} ||
        result.ptr != asciiValue.data() + asciiValue.size()) {
        return false;
    }
    out = parsed;
    return true;
}

template <typename Char>
int run(int argc, Char** argv) {
    using StringView = std::basic_string_view<Char>;
    const auto equals = [](StringView value, const char* ascii) {
        size_t i = 0;
        for (; ascii[i] != '\0'; ++i) {
            if (i >= value.size() || value[i] != static_cast<Char>(ascii[i])) {
                return false;
            }
        }
        return value.size() == i;
    };

    if (argc == 2 && equals(StringView(argv[1]), "--help")) {
        printUsage();
        return 0;
    }

    if (argc < 4 || !equals(StringView(argv[1]), "convert")) {
        printUsage();
        return 2;
    }

    const std::filesystem::path inputPath(argv[2]);
    const std::filesystem::path outputPath(argv[3]);
    ConvertOptions opts;

    for (int i = 4; i < argc; ++i) {
        const StringView option(argv[i]);
        if (equals(option, "--overwrite")) {
            if (opts.overwrite) {
                std::cerr << "--overwrite was specified more than once.\n";
                return 2;
            }
            opts.overwrite = true;
        } else if (equals(option, "--quality")) {
            if (opts.hasQuality || i + 1 >= argc) {
                std::cerr << "--quality requires one integer value and may be used once.\n";
                return 2;
            }
            int parsed = 0;
            if (!parseNonNegativeInt(StringView(argv[++i]), parsed) || parsed <= 0) {
                std::cerr << "Quality must be a positive integer.\n";
                return 2;
            }
            opts.quality = parsed;
            opts.hasQuality = true;
        } else if (equals(option, "--vbr")) {
            if (opts.hasVbr || i + 1 >= argc) {
                std::cerr << "--vbr requires one integer value (0-9).\n";
                return 2;
            }
            int parsed = 0;
            if (!parseNonNegativeInt(StringView(argv[++i]), parsed) || parsed > 9) {
                std::cerr << "VBR quality must be between 0 and 9.\n";
                return 2;
            }
            opts.vbrQuality = parsed;
            opts.hasVbr = true;
        } else if (equals(option, "--flac-level")) {
            if (opts.hasFlacLevel || i + 1 >= argc) {
                std::cerr << "--flac-level requires one integer value (0-8).\n";
                return 2;
            }
            int parsed = 0;
            if (!parseNonNegativeInt(StringView(argv[++i]), parsed) ||
                parsed < audio_io::flac::kFlacMinCompressionLevel ||
                parsed > audio_io::flac::kFlacMaxCompressionLevel) {
                std::cerr << "FLAC compression level must be between 0 and 8.\n";
                return 2;
            }
            opts.flacLevel = parsed;
            opts.hasFlacLevel = true;
        } else if (equals(option, "--vorbis-quality")) {
            if (opts.hasVorbisQuality || i + 1 >= argc) {
                std::cerr << "--vorbis-quality requires one float value (-0.1 to 1.0).\n";
                return 2;
            }
            const StringView valView(argv[++i]);
            std::string asciiVal;
            asciiVal.reserve(valView.size());
            for (Char ch : valView) asciiVal.push_back(static_cast<char>(ch));
            try {
                size_t consumed = 0;
                const float q = std::stof(asciiVal, &consumed);
                if (consumed != asciiVal.size() || q < -0.1f || q > 1.0f) {
                    std::cerr << "Vorbis quality must be between -0.1 and 1.0.\n";
                    return 2;
                }
                opts.vorbisQuality = q;
                opts.hasVorbisQuality = true;
            } catch (...) {
                std::cerr << "Vorbis quality must be a valid number between -0.1 and 1.0.\n";
                return 2;
            }
        } else if (equals(option, "--rate")) {
            if (opts.targetRate != 0 || i + 1 >= argc) {
                std::cerr << "--rate requires one positive sample rate in Hz.\n";
                return 2;
            }
            int parsed = 0;
            if (!parseNonNegativeInt(StringView(argv[++i]), parsed) || parsed <= 0) {
                std::cerr << "Target sample rate must be a positive integer.\n";
                return 2;
            }
            opts.targetRate = parsed;
        } else if (equals(option, "--channels")) {
            if (opts.targetChannels != 0 || i + 1 >= argc) {
                std::cerr << "--channels requires 1 (mono) or 2 (stereo).\n";
                return 2;
            }
            int parsed = 0;
            if (!parseNonNegativeInt(StringView(argv[++i]), parsed) ||
                (parsed != 1 && parsed != 2)) {
                std::cerr << "Target channels must be 1 or 2.\n";
                return 2;
            }
            opts.targetChannels = parsed;
        } else {
            std::cerr << "Unknown option.\n";
            return 2;
        }
    }

    return convertFile(inputPath, outputPath, opts);
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[]) {
    return run(argc, argv);
}
#else
int main(int argc, char* argv[]) {
    return run(argc, argv);
}
#endif
