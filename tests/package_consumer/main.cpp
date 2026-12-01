#include <audio_io/audio_reader.h>

int main()
{
    audio_io::AudioReader reader;
    const auto format = reader.readFormat("audio-io-package-smoke-missing.wav");
    const auto metadata = reader.readMetadata("audio-io-package-smoke-missing.wav");
    return format || metadata ? 1 : 0;
}
