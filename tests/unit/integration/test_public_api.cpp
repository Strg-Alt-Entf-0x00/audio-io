#include <audio_io/audio_reader.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::filesystem::path getCorpusDirectory() {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, "AUDIO_IO_CORPUS_DIR") != 0 ||
        value == nullptr) {
        return {};
    }
    const std::filesystem::path directory(value);
    std::free(value);
    return directory;
#else
    const char* value = std::getenv("AUDIO_IO_CORPUS_DIR");
    return value == nullptr ? std::filesystem::path{} :
                               std::filesystem::path(value);
#endif
}

bool isSupportedAudioFile(const std::filesystem::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });

    return extension == ".wav" || extension == ".wave" ||
           extension == ".mp3" || extension == ".flac" ||
           extension == ".oga" || extension == ".ogg";
}

} // namespace

int main() {
    const std::filesystem::path corpusDirectory = getCorpusDirectory();
    if (corpusDirectory.empty()) {
        std::cout << "Corpus integration checks skipped; "
                     "AUDIO_IO_CORPUS_DIR is not set.\n";
        return 77;
    }

    std::error_code error;
    if (!std::filesystem::is_directory(corpusDirectory, error) || error) {
        std::cerr << "AUDIO_IO_CORPUS_DIR does not refer to a readable directory.\n";
        return 1;
    }

    std::vector<std::filesystem::path> audioFiles;
    for (std::filesystem::recursive_directory_iterator it(corpusDirectory, error),
         end;
         !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error) && !error &&
            isSupportedAudioFile(it->path())) {
            audioFiles.push_back(it->path());
        }
        if (error) break;
    }
    if (error) {
        std::cerr << "Could not enumerate the configured audio corpus.\n";
        return 1;
    }

    std::sort(audioFiles.begin(), audioFiles.end());
    if (audioFiles.empty()) {
        std::cerr << "The configured corpus contains no supported audio files.\n";
        return 1;
    }

    audio_io::AudioReader reader;
    size_t passed = 0;
    for (const std::filesystem::path& path : audioFiles) {
        auto audio = reader.readFile(path);
        if (!audio) {
            std::cerr << "[FAIL] Corpus item " << (passed + 1)
                      << ": " << audio.error().message << '\n';
            return 1;
        }
        if (audio->samples.empty() || audio->format.sampleRateHz <= 0 ||
            audio->format.channelCount <= 0) {
            std::cerr << "[FAIL] Corpus item " << (passed + 1)
                      << " decoded to invalid audio data.\n";
            return 1;
        }

        ++passed;
        std::cout << "[PASS] Corpus item " << passed << " decoded.\n";
    }

    std::cout << "Decoded " << passed << " corpus file(s).\n";
    return 0;
}
