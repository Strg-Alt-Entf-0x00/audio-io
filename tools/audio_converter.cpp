#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>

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
        << "  audio-io-cli convert <input> <output> [--quality <value>] [--overwrite]\n"
        << "  audio-io-cli --help\n\n"
        << "Formats are selected from file extensions:\n"
        << "  WAV: .wav, .wave\n"
        << "  MP3: .mp3\n"
        << "  FLAC: .flac (native), .oga or .ogg (Ogg-FLAC)\n\n"
        << "Quality is output-specific: MP3 bitrate in kbit/s, WAV bit depth\n"
        << "(16, 24, 32-bit float), or FLAC bit depth (4-32).\n"
        << "Without --quality, format-specific library defaults are used.\n";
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

int convertFile(const std::filesystem::path& inputPath,
                const std::filesystem::path& outputPath,
                bool hasQuality,
                int quality,
                bool overwrite) {
    if (samePath(inputPath, outputPath)) {
        std::cerr << "Input and output refer to the same file.\n";
        return 2;
    }

    std::error_code error;
    if (!overwrite && std::filesystem::exists(outputPath, error)) {
        std::cerr << "Output file already exists. Use --overwrite to replace it.\n";
        return 2;
    }
    if (error) {
        std::cerr << "Could not check the output path: " << error.message() << '\n';
        return 2;
    }

    audio_io::AudioReader reader;
    auto audio = reader.readFile(inputPath);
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
    auto written = hasQuality
        ? writer.writeFile(outputPath, *audio, quality, &*metadata)
        : writer.writeFile(outputPath, *audio, &*metadata);
    if (!written) {
        std::cerr << "Could not write output: " << written.error().message << '\n';
        return 1;
    }
    if (!*written) {
        std::cerr << "The writer did not confirm output creation.\n";
        return 1;
    }

    std::cout << "Conversion completed.\n";
    return 0;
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
    bool hasQuality = false;
    bool overwrite = false;
    int quality = 0;

    for (int i = 4; i < argc; ++i) {
        const StringView option(argv[i]);
        if (equals(option, "--overwrite")) {
            if (overwrite) {
                std::cerr << "--overwrite was specified more than once.\n";
                return 2;
            }
            overwrite = true;
        } else if (equals(option, "--quality")) {
            if (hasQuality || i + 1 >= argc) {
                std::cerr << "--quality requires one integer value and may be used once.\n";
                return 2;
            }
            const StringView value(argv[++i]);
            std::string asciiValue;
            asciiValue.reserve(value.size());
            for (Char character : value) {
                if (character < static_cast<Char>('0') ||
                    character > static_cast<Char>('9')) {
                    std::cerr << "Quality must be a positive integer.\n";
                    return 2;
                }
                asciiValue.push_back(static_cast<char>(character));
            }
            int parsedQuality = 0;
            const auto result = std::from_chars(
                asciiValue.data(), asciiValue.data() + asciiValue.size(), parsedQuality);
            if (result.ec != std::errc{} ||
                result.ptr != asciiValue.data() + asciiValue.size()) {
                std::cerr << "Quality value is out of range.\n";
                return 2;
            }
            if (parsedQuality <= 0) {
                std::cerr << "Quality must be greater than zero.\n";
                return 2;
            }
            quality = parsedQuality;
            hasQuality = true;
        } else {
            std::cerr << "Unknown option.\n";
            return 2;
        }
    }

    return convertFile(inputPath, outputPath, hasQuality, quality, overwrite);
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
