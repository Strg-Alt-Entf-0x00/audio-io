# audio-io

audio-io is a C++20 library for reading, writing, and processing WAV, MP3, and
FLAC audio. It includes native MP3 and FLAC codec implementations.

The codec implementations do not require external runtime codec libraries.
File I/O uses Windows-specific implementations on Windows and standard C++
file I/O on other platforms.

## Project status

Version `1.0.0` identifies the current source version; it does not by itself
indicate a release with broad interoperability testing.

| Area | Current status |
|---|---|
| WAV read and write | Implemented |
| MP3 read | Native MPEG-1/2/2.5 Layer III decoding |
| MP3 write | Native MPEG-1 Layer III CBR encoding |
| FLAC read and write | Native FLAC and Ogg-FLAC |
| Metadata | ID3v2 for MP3, RIFF INFO for WAV, Vorbis comments and PICTURE for FLAC |
| BWF metadata | Structure and WAV reader partially implemented |
| Streaming | Implemented on Windows only |
| FLAC streaming | Not implemented |

The current codec scope is WAV, MP3, and FLAC/Ogg-FLAC. MP4/M4A/AAC support is
not planned.

## Supported formats

### WAV

Reading:

- PCM: 8-, 16-, 24-, and 32-bit
- IEEE float: 32-bit and 64-bit in the decoder
- 1 to 8 channels
- PCM sample rates from 8 kHz to 192 kHz
- WAVE_FORMAT_PCM
- WAVE_FORMAT_IEEE_FLOAT
- WAVE_FORMAT_EXTENSIBLE
- Other or unknown compressed formats are not supported

Writing:

- 16-bit PCM
- 24-bit PCM
- 32-bit IEEE float
- Channel count and bit depth are specified through the API

TPDF dithering can be used when writing 16- or 24-bit PCM.

### MP3

Reading:

- MPEG-1, MPEG-2, and MPEG-2.5 Layer III
- Mono and stereo
- CBR and VBR streams identified from MPEG frame data
- MPEG frame scanning for format information
- ID3v2 tags at the start of the file are skipped

Writing:

- MPEG-1 Layer III
- CBR
- Mono or stereo
- Sample rates: 32 kHz, 44.1 kHz, and 48 kHz
- Bit rates: 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, and
  320 kbit/s
- Optional ID3v2.3 tags

The encoder does not write XING/Info seek or gapless headers and does not
perform adaptive VBR encoding. For stereo PCM, joint stereo is used as an
encoder channel-mode hint. The public C++ API does not expose a separate stereo
mode selection or two-channel intensity-stereo mode.

The decoder supports MPEG-2.5 and MPEG-2/MPEG-1 frame structures. Compatibility
with specific encoder, tag, and configuration combinations should be validated
with the available decoder and integration tests.

### FLAC

Implemented containers:

- Native FLAC
- Ogg-FLAC

PCM limits:

- 1 to 8 channels
- 4 to 32 bits per sample
- Sample rates up to 1,048,575 Hz
- Up to 2^36 - 1 sample frames, as checked by the encoder
- Block sizes from 16 to 65,535 samples
- Up to 32 encoder threads

Implemented FLAC features:

- Vorbis comments
- PICTURE blocks
- SEEKTABLE
- Additional opaque metadata blocks
- PCM MD5 verification after decoding
- Frame-by-frame decoding through a callback
- Native FLAC and Ogg-FLAC packetization

Ogg chaining and incremental reading of compressed input are not implemented.
The general `AudioReader`/`AudioWriter` API uses normalized `float` samples.
For lossless integer PCM, use `FlacCodec::encodePcm()` and
`FlacCodec::decodePcm()`.

## Requirements

- C++20
- CMake 3.21 or newer
- Windows: MSVC
- Linux/macOS: GCC or Clang

Windows builds use Win32 file APIs. Other platforms use the standard C++ file
I/O implementation.

## Build

### Windows

The supplied script configures and builds with Visual Studio:

```bat
build.bat
build.bat debug
build.bat clean
```

The default configuration is `Release`. Build output is written to a log file.

To configure and build manually:

```bat
cmake -S . -B build -A x64 ^
  -DAUDIO_IO_BUILD_TESTS=ON ^
  -DAUDIO_IO_BUILD_TOOLS=ON
cmake --build build --config Release
```

### Linux and macOS

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DAUDIO_IO_BUILD_TESTS=ON \
  -DAUDIO_IO_BUILD_TOOLS=ON
cmake --build build
cmake --install build --prefix /usr/local
```

## CMake integration

When adding the source tree to another CMake project:

```cmake
add_subdirectory(path/to/audio-io)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE audio-io)
```

After installing the package:

```cmake
find_package(audio-io CONFIG REQUIRED)
target_link_libraries(app PRIVATE audio-io::audio-io)
```

## CMake options

| Option | Default for a top-level build | Description |
|---|---:|---|
| `AUDIO_IO_BUILD_TESTS` | `ON` | Build test executables |
| `AUDIO_IO_BUILD_TOOLS` | `ON` | Build the converter and developer tools |
| `AUDIO_IO_BUILD_EXAMPLES` | `ON` | Build the example programs |

All three options default to `OFF` when audio-io is included as a subproject.

## Public C++ API

The installed public headers are:

- `include/audio_io/audio_format.h`
- `include/audio_io/audio_reader.h`
- `include/audio_io/audio_writer.h`
- `include/audio_io/audio_metadata.h`
- `include/audio_io/audio_stream.h`
- `include/audio_io/flac.h`
- `include/audio_io/expected.h`
- `include/audio_io/export.h`

The installed CMake package exports the target `audio-io::audio-io`.

### AudioReader

```cpp
audio_io::AudioReader reader;

auto data = reader.readFile("input.flac");
if (!data) {
    // Handle data.error().message
}

auto format = reader.readFormat("input.mp3");
auto metadata = reader.readMetadata("input.wav");
```

Supported path types:

- `std::filesystem::path`
- `std::string`
- `const char*`
- On Windows: `std::wstring` and `const wchar_t*`

Supported input extensions:

- `.wav`, `.wave`
- `.mp3`
- `.flac`, `.oga`, `.ogg`

`ReadOptions` can request a target sample rate and channel count after decoding:

```cpp
audio_io::ReadOptions options;
options.targetSampleRateHz = 48000;
options.targetChannelCount = 1;

auto data = reader.readFile("input.mp3", options);
```

Implemented channel conversions:

- Stereo to mono by arithmetic mean
- Mono to stereo by duplication
- Other channel counts and conversions are rejected

Sample-rate conversion uses a Kaiser-windowed sinc resampler with 64 filter
taps. Output is computed for each channel and then interleaved.

### AudioWriter

```cpp
audio_io::AudioWriter writer;

auto result = writer.writeFile("output.wav", *data, 16);
if (!result) {
    // Handle result.error().message
}
```

Without a quality argument, `writeFile()` uses:

- MP3: 192 kbit/s
- Other supported formats: 16-bit

The quality argument means:

- MP3: CBR bit rate
- WAV: 16-, 24-, or 32-bit
- FLAC: 4 to 32 bits per sample

Supported output extensions:

- `.wav`, `.wave`
- `.mp3`
- `.flac`
- `.oga`, `.ogg`

Direct encoding and file-writing functions include:

- `encodeMp3()`
- `encodeWav()`
- `encodeFlac()`
- `writeToFile()`

The float-sample API expects interleaved normalized PCM. MP3 and FLAC reject
non-finite samples. MP3 samples outside the representable range are clipped to
`[-1, 1]`.

### AudioData

```cpp
struct AudioData {
    std::vector<float> samples;
    AudioFormat format;
};
```

`samples` contains interleaved normalized float samples. For stereo, the order
is `L, R, L, R, ...`. Buffer duration is
`totalSampleFrames / sampleRateHz`.

### AudioFormat

`AudioFormat` contains:

- `sampleRateHz`
- `channelCount`
- `sampleFormat`
- `fileFormat`
- `bitDepth`
- `bitrateKbps`
- `isVbr`
- `totalSampleFrames`
- Calculated duration
- Bytes per sample frame

### AudioMetadata

The common metadata structure contains title, artist, album, genre, comment,
recording year, track number, duration, cover art and MIME type, and optional
BWF metadata.

`audio_io::flac::FlacMetadata` additionally supports:

- Multiple PICTURE blocks
- Additional Vorbis comments
- SEEKTABLE entries
- Opaque metadata blocks
- Vendor string

### FLAC-specific API

```cpp
audio_io::flac::FlacCodec flac;

auto pcm = flac.decodePcm("input.flac");
if (!pcm) {
    // Handle pcm.error().message
}

auto encoded = flac.encodePcm(*pcm);
auto nativeFormat = flac.readFormat("input.flac");
auto flacMetadata = flac.readMetadata("input.flac");
```

`decodePcmFrames()` decodes one frame at a time and verifies the STREAMINFO MD5
at completion. The callback receives a frame after CRC and value-range checks.
Returning `false` from the callback stops decoding.

## Streaming

`AudioStream` provides a chunk-based decoder.

Current support:

- Windows only
- WAV streaming
- MP3 streaming
- No FLAC streaming
- Optional resampling during reads
- Position reporting and seeking
- MP3 seeking follows MPEG frame boundaries; it is not direct byte-address
  seeking

Streaming reports an implementation error on Linux and macOS.

```cpp
audio_io::AudioStream stream;

audio_io::AudioStreamConfig config;
config.chunkSizeFrames = 4096;
config.bufferChunks = 3;
config.targetSampleRateHz = 48000;

auto opened = stream.open("input.wav", config);
if (!opened) {
    // Handle opened.error().message
}

while (!stream.isEndOfStream()) {
    auto chunk = stream.readChunk();
    if (!chunk) {
        break;
    }
    if (!chunk->empty()) {
        // chunk->size() float samples
    }
}
```

`AudioWriteStream` is also implemented only on Windows. It supports WAV and
MP3 output. WAV RIFF sizes are patched when the stream is closed; MP3 audio is
buffered until close.

## Examples

### Convert formats through the API

```cpp
#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>

int main() {
    audio_io::AudioReader reader;
    audio_io::AudioWriter writer;

    auto input = reader.readFile("input.mp3");
    if (!input) return 1;

    auto output = writer.writeFile("output.flac", *input, 24);
    return output && *output ? 0 : 1;
}
```

Source and destination formats are selected from their file extensions. Any
conversion between the supported formats is possible: WAV, MP3, native FLAC,
and Ogg-FLAC. Audio is decoded and re-encoded; MP3 output is lossy. The CLI
converter can forward common metadata.

### Resample while reading

```cpp
#include <audio_io/audio_reader.h>

int main() {
    audio_io::AudioReader reader;

    audio_io::ReadOptions options;
    options.targetSampleRateHz = 48000;
    options.targetChannelCount = 2;

    auto input = reader.readFile("input.wav", options);
    return input ? 0 : 1;
}
```

## Command-line converter

`audio-io-cli` reads the source format and selects the output format from the
destination extension:

```text
audio-io-cli convert <input> <output> [--quality <value>] [--overwrite]
audio-io-cli --help
```

Supported input and output extensions are `.wav`, `.wave`, `.mp3`, `.flac`,
`.oga`, and `.ogg`. `.flac` selects native FLAC; `.oga` and `.ogg` select
Ogg-FLAC. Every supported source format can be converted to every supported
destination format.

`--quality` is output-specific:

- MP3: CBR bit rate in kbit/s
- WAV: 16- or 24-bit PCM, or 32-bit IEEE float
- FLAC/Ogg-FLAC: integer bit depth from 4 to 32 bits

Without `--quality`, the `AudioWriter::writeFile()` defaults apply: 192 kbit/s
for MP3 and 16-bit for WAV/FLAC. Existing output files are not overwritten
unless `--overwrite` is specified. Common metadata is read and passed to the
writer; metadata unsupported by the destination format can cause a write
error.

## Project structure

```text
include/audio_io/
├── audio_format.h
├── audio_reader.h
├── audio_writer.h
├── audio_metadata.h
├── audio_stream.h
├── flac.h
├── expected.h
└── export.h

src/
├── audio_reader.cpp
├── audio_writer.cpp
├── audio_stream.cpp
├── io/
├── resampler/
├── metadata/
├── wave/
├── flac/
└── mp3/

tests/
├── wave/
│   └── test_wav_codec.cpp
├── mp3/
│   ├── test_encoder.cpp
│   ├── test_encoder_roundtrip.cpp
│   └── test_planar_conversion.cpp
├── flac/
│   ├── test_flac_codec.cpp
│   └── test_flac_integration.cpp
└── integration/
    ├── test_public_api.cpp
    └── test_streaming.cpp

tools/
├── audio_converter.cpp
├── codec_benchmark.cpp
├── resampler_inspector.cpp
├── mp3_decoder_probe.cpp
└── mp3_decoder_probe_wav.cpp

examples/
├── read_audio_file.cpp
└── stream_and_resample.cpp

build.bat
CMakeLists.txt
CHANGELOG.md
LICENSE
README.md
```

## Error handling

Operations return `Expected<T, AudioError>` or
`Expected<T, FlacError>` from `FlacCodec`.

```cpp
auto result = reader.readFile("audio.mp3");
if (!result) {
    std::cerr << result.error().message << '\n';
    std::cerr << "System error code: "
              << result.error().systemErrorCode << '\n';
}
```

On Windows, `systemErrorCode` contains a Win32 or filesystem error code. On
other platforms, or for format-related errors, it is typically `0`.

## Tests

The CMake test configuration includes WAV, MP3, FLAC, streaming, resampling,
and integration test programs.

```sh
ctest --test-dir build --output-on-failure
```

With a multi-configuration generator such as Visual Studio, specify the
configuration:

```bat
ctest --test-dir build -C Release --output-on-failure
```

The tests validate implementation behavior but do not guarantee complete
MPEG or FLAC interoperability with every encoder, container, and tag
combination.

The optional corpus integration test decodes supported audio files found
recursively under `AUDIO_IO_CORPUS_DIR`. If the variable is unset, CTest marks
that test as skipped. If set, it must refer to a directory containing at least
one supported audio file; files that cannot be decoded fail the test. The other
tests use synthetic data and do not require an external corpus. Set the path
locally or in the CI environment rather than in a tracked project
configuration. Under CTest, relative values are resolved from the repository
root.

## Installation and packages

A local installation contains the public SDK layout:

```text
install/
├── bin/
│   └── audio-io.dll
├── lib/
│   ├── audio-io.lib
│   └── cmake/audio-io/
└── include/audio_io/
```

On Windows, `audio-io.dll` is the runtime library and `audio-io.lib` is the
linker import library; both are required. On Linux and macOS, the corresponding
runtime library is installed under `lib/`.

The Windows build script also creates a ZIP package under `package/`. It
contains the runtime library, CLI converter, import library, public headers,
CMake package files, and documentation. The CLI converter is installed in
`bin/` beside the DLL. Tests, diagnostic tools, and examples are not included
in the SDK package.

## License

This project is distributed under the
[PolyForm Noncommercial License 1.0.0](LICENSE).

Private use, hobby projects, education, research, and other noncommercial uses
are permitted under the license. Commercial use is not permitted. A separate
license from the rights holder is required for commercial use.
