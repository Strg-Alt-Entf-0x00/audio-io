#include <audio_io/audio_reader.h>
#include <audio_io/audio_transcoder.h>

int main()
{
    const auto outputFormats = audio_io::AudioTranscoder::supportedOutputFormats();
    if (outputFormats.size() != 5) {
        return 1;
    }

    audio_io::AudioReader reader;
    const auto format = reader.readFormat("audio-io-package-smoke-missing.wav");
    const auto metadata = reader.readMetadata("audio-io-package-smoke-missing.wav");
    return format || metadata ? 1 : 0;
}
