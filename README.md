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
| MP3 read | Native MPEG-1/2/2.5 Layer III decoding; intensity-stereo validation incomplete |
| MP3 write | Native MPEG-1/2/2.5 Layer III CBR, ABR, and VBR encoding |
| FLAC read and write | Native FLAC and Ogg-FLAC |
| Metadata | ID3v2 for MP3, RIFF INFO for WAV, Vorbis comments and PICTURE for FLAC |
| BWF metadata | Reader extracts common fixed fields; writer emits versions 0 and 1; loudness fields and coding history are not exposed |
| Streaming | WAV, MP3, and FLAC/Ogg-FLAC on Windows only |
| FLAC streaming | Bounded decoded-chunk queue; seeking re-decodes from the beginning |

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
- Output with more than two channels uses WAVE_FORMAT_EXTENSIBLE with an
  unspecified channel mask; the API preserves interleaved channel order but
  does not expose speaker-layout metadata

TPDF dithering can be used when writing 16- or 24-bit PCM.

### MP3

Reading:

- MPEG-1, MPEG-2, and MPEG-2.5 Layer III
- Mono and stereo
- CBR and VBR streams identified from MPEG frame data
- MPEG frame scanning for format information
- ID3v2 tags at the start of the file are skipped

MPEG-1 intensity stereo has per-band reconstruction for long, short, and mixed
blocks, including the combined mid/side case. MPEG-2/2.5 intensity stereo now
has LSF scalefactor parsing, illegal-position handling, and long/short/mixed
reconstruction with focused tests. Independent files decoded locally did not
contain LSF intensity-stereo frames, so that path still needs external
interoperability validation. A focused regression checks the local MPEG-2.5
8 kHz mixed-band boundary and reordering; independent geometry validation is
still open. Huffman region 0 now ends at the long/short boundary for mixed
blocks, including 36 spectral lines at 22.05 kHz and 72 at 8 kHz. Focused
tests cover MPEG-1 and LSF mixed-block scalefactors,
requantization, short-window reordering, and switched-block Huffman region
boundaries. Locally assembled mixed frames pass through the native decoder,
including an MPEG-2.5 8 kHz case; an LSF stereo case also carries a nonzero
Huffman pair. These synthetic checks do not replace independent PCM
validation. FFmpeg warns that 8 kHz switched blocks are not implemented in its
decoder, so independent validation remains open.

MPEG-1 short-block decoding now processes all 13 spectral bands, including the
highest band whose scalefactor is implicit zero. Requantization, short-band
reordering, and mixed mid/side reconstruction have focused regressions for
that terminal band.

### MP3 PCM polarity check (2026-11-29 11:30 CET)

Stereo tone MP3s decoded by audio-io Release and FFmpeg 9.0.1 were compared
sample-for-sample by index after trimming 150 ms from each end. The table shows
the Pearson correlation for each channel:

| Sample rate | Left | Right |
|---:|---:|---:|
| 8 kHz | 0.884501 | 0.985106 |
| 11.025 kHz | 0.999002 | 0.997346 |
| 22.05 kHz | 0.999752 | 0.999986 |
| 32 kHz | 0.999158 | 0.999651 |
| 44.1 kHz | 0.999907 | 0.999752 |
| 48 kHz | 0.999964 | 0.999405 |

The six-rate matrix was repeated after the MPEG-1 short-band correction; the
reported values were unchanged.

This narrow tone check supports the corrected synthesis polarity, but is not a
general decoder-quality claim. An earlier decode of a separate independent
48 kHz stereo fixture had near-zero same-index correlation and no meaningful
alignment within +/-5000 samples. After the subsequent short-block Huffman
boundary correction, the exact 251-frame fixture now correlates at 0.999151
in both channels, with 20.0 s16 RMSE. The recheck is recorded in the
[interoperability report](.data/runs/2026-11-29_103920_mp3-switched-block-interoperability/result.txt).
Other signal types and encoder modes still need validation. The original tone
fixtures, comparison method, and additional measurements are recorded in
`.data/runs/2026-11-29_111607_mp3-stereo-pcm-investigation/result.txt`.

### MP3 transient interoperability check (2026-11-29 11:50 CET)

A 48 kHz mono 19 kHz burst stream independently encoded by libmp3lame at
320 kbit/s was decoded by audio-io Release and FFmpeg 9.0.1. With bit-reservoir
use disabled, both produced 145152 samples, but same-index PCM correlation was
0.855522. Active long-block granules averaged 0.9994 correlation; active
stop-block granules averaged 0.2334. A rebuilt Debug decoder produced
byte-identical PCM to Release. The discrepancy remains unresolved and blocks
release readiness; these measurements are diagnostic, not a general quality
assessment. See the [run report](.data/runs/2026-11-29_115010_mp3-no-reservoir-transient-check/result.txt).

### MP3 transient frequency sweep (2026-11-29 12:00 CET)

Independent 320 kbit/s libmp3lame encodes of 48 kHz mono sine bursts were
decoded by audio-io Release and FFmpeg 9.0.1. All comparisons used 145152
same-index samples; the reservoir was disabled. The per-granule values are
mean Pearson correlations grouped by the audio-io trace's block type:

| Burst tone | Overall | Long | Start | Short | Stop |
|---:|---:|---:|---:|---:|---:|
| 1 kHz | 0.826519 | 0.998 | 1.000 | 0.509 | 0.444 |
| 5 kHz | 0.861749 | 0.999 | 1.000 | 0.450 | 0.063 |
| 10 kHz | 0.808079 | 0.999 | 1.000 | 0.455 | 0.163 |
| 19 kHz | 0.830362 | 0.998 | 1.000 | 0.407 | 0.195 |

The mismatch is not limited to the highest spectral band; it is concentrated
in active short/stop granules. All switched granules in this sweep have
`mixed_block_flag=0`; mixed-block handling was not tested. The specific
defective stage is not yet identified, so MP3 transient interoperability
remains a release blocker. See the [frequency-sweep report](.data/runs/2026-11-29_120035_mp3-transient-band-sweep/result.txt).

### MP3 short-block Huffman boundary correction (2026-11-29 12:15 CET)

Follow-up isolated an incorrect Huffman region-0 boundary for pure short
blocks: it was derived from a short scalefactor band instead of the fixed
36-value boundary (72 values at 8 kHz). After correction, the same four
independent 48 kHz libmp3lame streams improved from correlations of
0.808-0.862 to 0.999860-0.999861 against FFmpeg 9.0.1. Same-index RMSE fell
from 3036-3756 to 97.37-97.67 signed-16-bit units. The outputs are not
byte-identical and the result is limited to these fixtures; broader MP3
interoperability and release validation remain open. The full Windows Release
CTest suite passed 14/14. See the
[correction report](.data/runs/2026-11-29_121033_mp3-short-huffman-boundary-fix/result.txt).

### MP3 LSF band geometry and rate/channel matrix (2026-11-29 12:26 CET)

The 24 kHz MPEG-2 long scalefactor-band table incorrectly used 22.05 kHz
boundaries; LSF tables also omitted the terminal implicit-zero bands. The
decoder now uses the complete geometry for Huffman regions, requantization,
short-block reordering, and LSF stereo reconstruction. The encoder quantizer
also covers the complete long/short spectrum.

An independent libmp3lame CBR matrix covers nine sample rates, mono and stereo
(18 streams), compared against FFmpeg 9.0.1 with same-index, untrimmed PCM.
All streams produced matching decoded sample counts. Correlation/RMSE per
channel:

| Rate | Mono | Stereo L | Stereo R |
|---:|---:|---:|---:|
| 8 kHz | 0.999928 / 90.7 | 0.999928 / 90.8 | 0.999635 / 153.4 |
| 11.025 kHz | 0.999935 / 86.7 | 0.999935 / 86.7 | 0.999640 / 152.8 |
| 12 kHz | 0.999936 / 86.2 | 0.999936 / 86.1 | 0.999640 / 152.9 |
| 16 kHz | 0.999940 / 84.5 | 0.999940 / 84.6 | 0.999644 / 154.4 |
| 22.05 kHz | 0.999943 / 82.7 | 0.999943 / 82.4 | 0.999646 / 154.9 |
| 24 kHz | 0.999944 / 82.2 | 0.999944 / 83.1 | 0.999647 / 154.5 |
| 32 kHz | 0.999946 / 81.1 | 0.999946 / 81.1 | 0.999647 / 155.3 |
| 44.1 kHz | 0.999948 / 80.0 | 0.999947 / 80.2 | 0.999648 / 155.7 |
| 48 kHz | 0.999948 / 79.8 | 0.999948 / 80.1 | 0.999649 / 155.4 |

Each cell is Pearson correlation / RMSE in signed-16-bit units. The earlier
24 kHz mono correlation of 0.783236 and stereo-right correlation of 0.519233
rose to 0.999944 and 0.999647 respectively. The 12 kHz stereo-right outlier
also rose from 0.937660 to 0.999640. Outputs are not byte-identical; this
generated CBR burst matrix is not a broad quality or standards-conformance
claim. Release CTest passed 14/14. Fixtures, hashes, sample counts, and
measurement details are in the
[matrix report](.data/runs/2026-11-29_121745_mp3_all_rate_channel_interop/result.txt).
Other decoder, encoder-mode, transient/music-corpus, and platform validation
remain open; audio-io is not release-ready.

Writing:

- MPEG-1, MPEG-2, and MPEG-2.5 Layer III
- CBR, average-bitrate (ABR), and quality-budget-driven VBR
- Mono or stereo
- Stereo encoding uses Mid/Side transformation; intensity-stereo encoding is
  not implemented
- Sample rates: 8, 11.025, 12, 16, 22.05, 24, 32, 44.1, and 48 kHz
- MPEG-1 bit rates: 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224,
  256, and 320 kbit/s
- MPEG-2/2.5 bit rates: 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128,
  144, and 160 kbit/s
- Optional ID3v2.3 tags

MP3 metadata writing supports the listed text tags, year, track number, and
duration. Input strings are UTF-8 and are encoded as UTF-16 with a BOM as
required by ID3v2.3. Invalid UTF-8 is rejected.
Cover art and BWF metadata are not supported by the MP3 writer and return an
error rather than being silently dropped.

The `encodeMp3()` convenience overload defaults to 320 kbit/s for MPEG-1 and
128 kbit/s for MPEG-2/2.5. `writeFile()` without an explicit quality uses
192 kbit/s for MPEG-1 and 128 kbit/s for MPEG-2/2.5. Explicit CBR bitrates
must belong to the selected MPEG version's table.
The `Mp3EncodeOptions` overload also exposes frame CRC protection. A bitrate
of `0` selects a mode-specific default: CBR 320/128 kbit/s, ABR 192/128 kbit/s,
and VBR maximum 320/160 kbit/s for MPEG-1 versus MPEG-2/2.5. CBR bitrates and
VBR maximum bitrates must use a standard table value. For VBR, set `rateMode` to
`Mp3RateMode::VariableBitrate`; `vbrQuality` ranges from 0 (highest bit budget)
to 9 (lowest bit budget), not a perceptual-quality guarantee.
The q9 budget includes a nonzero reserve above the minimum frame
payload, modulated by frame complexity. The frame writer still selects the
lowest legal bitrate that can contain each encoded frame, so simple frames
may remain at the minimum rate and q9 may produce a near-constant-rate stream.
This tuning has only been checked on a limited local corpus; numeric quality
values are not equivalent across encoders or a perceptual-quality guarantee.

For ABR, set `rateMode` to `Mp3RateMode::AverageBitrate`. The bitrate is an
average-rate budget and may be any integer within the MPEG version's supported
range. Frames use legal table bitrates; unused budget can carry forward for up
to ten frames. The target is an upper average-rate budget, not a promise to use
all available bits, so simple or short inputs may average below it; no exact
target-hit guarantee is made. The average encoded frame size is kept at or
below the requested target.

By default, the C++ writer prepends an `Info` frame for CBR or a `Xing` frame
for ABR/VBR, with frame/byte counts, a seek table when it fits, and a
LAME-compatible gapless tag. `Mp3EncodeOptions::writeXingHeader` and
`writeGaplessInfo` control these features; gapless metadata requires the Xing
header. Disabling both emits MP3 audio frames without this metadata. The
gapless tag identifies this encoder with the `LAMEaio01` marker; it does not
claim that LAME encoded the stream. Very small MPEG-2/2.5 frames may use a
higher legal bitrate in the non-audio metadata frame so the tag fits; audio
frame rate control is unchanged. Optional byte-count and seek-table fields are
omitted if the metadata frame cannot hold them. For stereo PCM, joint stereo
is used as an encoder channel-mode hint. The public C++ API does not expose a
separate stereo mode selection or two-channel intensity-stereo mode.

The reader recognizes a first-frame Xing/Info header and applies delay/padding
from LAME- and Lavc-style tags, including the writer's audio-io marker.
Selected FFmpeg/libmp3lame profiles spanning MPEG-1, MPEG-2, and MPEG-2.5 now
decode to the exact source length and align at sample zero. This is not yet
broad tag/encoder conformance coverage.

### MP3 Xing/Info writer interoperability (2026-11-29 14:38 CET)

The default C++ writer now emits Xing/Info and gapless metadata. The configured
Windows Release CTest suite passed 14/14; MP3 rate/channel tests verified exact
decoded sample counts across the tested CBR, ABR, and VBR profiles. FFmpeg
9.0.1 decoded 253 CBR fixtures (all nine standard rates, mono/stereo, every
legal bitrate, plus a CRC-protected case), 18 ABR fixtures, and 21 VBR
fixtures. A separate one-second 44.1-kHz mono probe produced externally
reported durations of 1.000 s for CBR, ABR, and VBR; a 22.05-kHz mono 8-kbit/s
CBR edge fixture was also recognized and decoded. These are interoperability
and exact-length checks, not a broad MP3 quality or LAME-performance claim.
An FFmpeg input seek to 2.5 s in a 5.0155-s ABR fixture returned 0.5 s of PCM;
it matched the full decode at zero lag (correlation 0.999872). This is one
seek-table smoke test, not exhaustive seeking validation.
Fixture hashes and raw files:
`.data/runs/2026-11-29_143848_mp3_xing_writer_interop/`.

Current Windows Release diagnostics (2026-11-29) passed the configured
14-test CTest suite after the MP3 tail-padding change. A repeated 10-file
VBR comparison (32 kHz mono and 48 kHz stereo; q0/q4/q9) found no measured
tail shortfall after the observed decoder delay. However, the 48 kHz stereo
q9 group had median raw correlation/SNR of 0.960766 / 10.73 dB for audio-io
versus 0.997220 / 22.55 dB for FFmpeg/libmp3lame. These are local-corpus
objective diagnostics, not listening tests; q values do not ensure equal
bitrate or quality. This does not establish general quality or release
readiness. Full data and limitations:
`.docs/mp3-performance-overview.txt`.

A matched CBR 64 kbit/s smoke matrix also covered nine MP3 rates, mono/stereo,
and three synthetic signals (54 cases). Every stream reported 64 kbit/s.
Median file sizes were 16,543 / 16,512 bytes, raw SNR 25.57 / 25.08 dB, and
mean-channel correlation 0.998631 / 0.999694 (audio-io / FFmpeg/libmp3lame).
This single-pass, synthetic diagnostic is not a perceptual or stable
performance benchmark; correlation and SNR do not establish which sounds
better.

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
- Linux: GCC or Clang

Windows builds use Win32 file APIs for incremental WAV/MP3 streaming and
native FLAC worker I/O. Linux uses the shared in-process decoders and
delivers chunked and seekable PCM views; portable streaming loads the complete
decoded PCM and is not an incremental compressed-input implementation.
macOS is outside the supported platform scope.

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

### Linux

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
| `AUDIO_IO_ENABLE_AVX2` | `ON` | Build isolated AVX2/FMA kernels when supported; turn off for fallback validation |

The three build-component options above default to `OFF` when audio-io is
included as a subproject. `AUDIO_IO_ENABLE_AVX2` remains enabled by default
when the compiler and target architecture support it.
Disabling `AUDIO_IO_ENABLE_AVX2` uses the scalar resampler and the MP3 SSE2
fallback on x86; it does not disable SSE2.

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

`readMetadata` reports an error for missing or unreadable files. A valid file
without metadata tags can still return empty metadata.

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
BWF metadata. The WAV reader extracts the common fixed fields from `bext`
chunks. WAV writing stores the supported fields before audio data and accepts
versions 0 and 1; version 1 supports a 64-byte UMID. Loudness fields and
coding history are not represented by the public metadata structure.
Fixed-width BWF text fields must be printable ASCII and fit their field
widths; dates and times use valid `YYYY-MM-DD` and `HH:MM:SS` values.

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
- WAV PCM 8/16/24/32-bit and IEEE float32/64 conversion
- MP3 streaming
- MP3 Xing/Info gapless delay and padding are trimmed during streaming
- Native FLAC and Ogg-FLAC streaming
- FLAC decoded-ahead buffering is limited by `bufferChunks`
- Optional stateful resampling across chunk boundaries
- With resampling enabled, the reported sample rate, duration, positions, and
  seek positions refer to the resampled output
- Position reporting and seeking
- MP3 seeking follows MPEG frame boundaries; it is not direct byte-address
  seeking
- FLAC seeking restarts decoding at the beginning and discards samples up to
  the target; seek latency therefore grows with the target position

Linux provides a portable in-process streaming implementation backed by the
shared decoders. It loads and decodes the complete PCM file, exposes chunked
reads and seek slices, and is not an incremental compressed-input streaming
implementation. Linux validation currently covers WSL2; a native distribution
and hardware matrix is not complete. macOS is outside the supported platform
scope.
FLAC compressed input is memory-mapped, and Ogg-FLAC demuxing can buffer the
compressed stream. The bounded queue limits decoded-ahead PCM, not total
compressed-input memory or total seek work. Streaming resampling preserves
filter history and rational phase across source chunks, flushes the filter at
end of input, and may read ahead to satisfy its filter lookahead. A resampled
seek restarts the source decoder and advances to the requested output frame.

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
MP3 output. WAV RIFF sizes are patched when the stream is closed, including
padding for odd-sized PCM data; writes and final header updates report errors.
MP3 audio is buffered until close. Non-empty metadata is not supported by
`AudioWriteStream`; use `AudioWriter::writeFile()` when writing tags.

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

To validate the installed CMake package with an independent consumer, first
configure and build audio-io, then run this from the repository root:

```sh
cmake -DAUDIO_IO_SOURCE_DIR=. -DAUDIO_IO_BUILD_DIR=build \
  -DAUDIO_IO_CONFIG=Release -P tests/package_consumer/validate.cmake
```

The script installs the selected configuration, configures and builds the
consumer with the generator and compiler recorded in the build cache, then
runs it. Validation artifacts are kept under
`build/package-consumer-validation/`.

The corpus integration test decodes supported audio files recursively. CMake
uses `AUDIO_IO_CORPUS_DIR` when configured with `-D` or present in the
environment; otherwise it automatically selects `.data/outputs`, then
`.data/input_pcm`, when either directory exists. A selected directory must
contain at least one supported audio file, and any decode failure fails the
test. If no corpus is available, CTest marks this test as skipped. For CI or a
custom local corpus, configure with
`-DAUDIO_IO_CORPUS_DIR=<path>`; relative paths are resolved from the repository
root. The other tests use synthetic data and do not require a corpus.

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
linker import library; both are required. On Linux, the corresponding runtime
library is installed under `lib/`.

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
