// ==============================================================================
// read_audio_file.cpp - Simple Audio File Reading Example
// ==============================================================================

#include <audio_io/audio_reader.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>

using namespace audio_io;

int readAudioFile(const std::filesystem::path& filename) {
    AudioReader reader;

    auto result = reader.readFile(filename);
    if (!result) {
        std::cerr << "Error: " << result.error().message << "\n";
        return 1;
    }

    const AudioData& audio = *result;
    std::cout << "Sample Rate: " << audio.format.sampleRateHz << " Hz\n";
    std::cout << "Channels: " << audio.format.channelCount << "\n";
    std::cout << "Sample Count: " << audio.samples.size() << "\n";

    const double duration =
        static_cast<double>(audio.samples.size()) /
        audio.format.channelCount /
        static_cast<double>(audio.format.sampleRateHz);
    std::cout << "Duration: " << duration << " seconds\n";

    float peak = 0.0f;
    for (float sample : audio.samples) {
        peak = std::max(peak, std::abs(sample));
    }
    std::cout << "Peak Level: " << peak << "\n";
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[]) {
    if (argc != 2) {
        std::wcerr << L"Usage: " << argv[0] << L" <audio_file>\n";
        return 1;
    }
    return readAudioFile(std::filesystem::path{argv[1]});
}
#else
int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::cerr << "Usage: " << argv[0] << " <audio_file>\n";
        return 1;
    }
    return readAudioFile(std::filesystem::path{argv[1]});
}
#endif
