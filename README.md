# audio-io

audio-io is a C++20 library for reading, writing, transcoding, and live-streaming
WAV/RF64, MP3, FLAC/Ogg-FLAC, and Ogg-Vorbis audio, plus clean-room ADTS/MP4/M4A
container demuxing/muxing and an optional pluggable OS codec backend registry.

All core codecs (WAV/RF64, MP3, FLAC, Ogg, Vorbis I) are 100% clean-room
implementations with zero external runtime codec dependencies. File I/O uses
Windows-specific implementations on Windows and standard C++ file I/O on other
platforms.

## Project status

Version `1.1.0` is release-ready across **x86_64** and **ARM64 (AArch64 NEON)**. All **20 non-corpus CTest suites** pass (and all **21/21 suites** pass with the EBU Tech 3253 SQAM corpus configured, including the deterministic fuzzing + short/long-file seeking hardening suite); builds have zero warnings under `-Wall -Wextra -Wpedantic -Werror` (AVX2+FMA on x86_64, AdvSIMD+FMA NEON on ARM64, and portable scalar builds) and **zero errors, undefined behavior, or memory leaks under ASan + UBSan + LSan**. The FLAC decoder passes **100% of the IETF RFC 9639 official conformance testbench** (`64/64` subset streams with full CRC-8/CRC-16/MD5 verification and `11/11` faulty streams cleanly rejected on both x86_64 and ARM64), the clean-room Vorbis I decoder & encoder match FFmpeg/`libvorbis` to float32 machine epsilon (`2.8×10⁻⁸ – 3.2×10⁻⁸` RMS), and all MP3/FLAC/Vorbis benchmark bitstreams validate cleanly with zero FFmpeg decode errors across the EBU Tech 3253 SQAM, Xiph Sintel 48 kHz (stereo and 5.1 surround), and 20-track adversarial killer-sample corpora.

| Area | Status |
|---|---|
| WAV / RF64 read and write | Production-ready (8/16/24/32-bit PCM, 32/64-bit IEEE float, RF64 `ds64`, 1–8 ch with `dwChannelMask`, ARM64 NEON PCM→float, TPDF dithering) |
| MP3 read | Production-ready native MPEG-1/2/2.5 Layer III decoder (AVX2+FMA / SSE2 / ARM64 NEON / scalar, 2-level O(1) Huffman LUTs, O(1)-RAM `readFormat`, sub-ms random-access seek, ISO/IEC 11172-4 compliant RMS `1.6×10⁻⁶–1.8×10⁻⁶`) |
| MP3 write | Production-ready native CBR, ABR, and VBR encoder with ISO 226 HF ATH, Johnston SFM tonality, BMLD M/S stereo, RMS `subblock_gain` pre-echo guard, SFB21/HF-aware NMR noise shaping, AVX2+FMA & ARM64 NEON 512-pt psychoacoustic FFT / MDCT-36 / quantization kernels, 511-byte bit reservoir, and incremental chunked `Mp3StreamEncoder` |
| FLAC read and write | Production-ready native FLAC and Ogg-FLAC (levels `0–8`, 8-lag AVX2+FMA & 16-lag ARM64 NEON LPC kernels, 1–8 ch surround, 100% bit-exact, **100% RFC 9639 subset & faulty conformance**, multi-threaded encoder, O(1)-RAM `FlacStreamEncoder`, sub-ms `SEEKTABLE` & `O(log N)` CRC-verified bisection seeking, live frame decoding, MD5 verification) |
| Ogg & Vorbis I read and write | Production-ready clean-room RFC 3533 Ogg demuxer/muxer (incl. chained radio streams) + full Vorbis I decoder (`2.8×10⁻⁸` RMS vs FFmpeg/`libvorbis`, 1–8 ch, AVX2+FMA & ARM64 NEON MDCT/IMDCT, O(1)-RAM `readFormat`/`readMetadata`, sub-ms Ogg page-bisection seeking) and clean-room dual-block/Floor-1/polar-coupled Vorbis I encoder (`3.2×10⁻⁸` self-vs-FFmpeg RMS) |
| Live Internet Radio (RX & TX) | Production-ready network-free `LiveAudioDecoder` & `LiveAudioEncoder` with Shoutcast/Icecast ICY in-band metadata demuxing, Chained-Ogg track switching, and incremental WAV/MP3/FLAC/Ogg-Vorbis/ADTS streaming (`357× RT` x86_64 / `216× RT` ARM64 Ogg-Vorbis RX) |
| ADTS / MP4 / M4A / Opus containers & OS backends | Clean-room ADTS framer, ISO-BMFF MP4/M4A demuxer, iTunes `ilst` tag reader, fast-start M4A muxer, Ogg-Opus container/tag support, and thread-safe `CodecBackendRegistry` with optional Windows Media Foundation MFT backend (`AUDIO_IO_ENABLE_WMF`) |
| Resampling & Surround | Production-ready 64-tap Kaiser-windowed sinc resampler (zero-copy AVX2+FMA / ARM64 NEON / scalar, `-104.21 dB` stopband rejection, O(1) bit-exact `seekToOutputFrame`) + peak-safe ITU-R BS.775 downmix (`3.0`–`7.1` → Stereo/Mono) |
| Metadata & Synced Lyrics | ID3v2.3/2.4 (`APIC`, `USLT`, binary `SYLT`), RIFF/RF64 INFO + BWF v0/v1, Vorbis comments + PICTURE + SEEKTABLE, iTunes MP4 tags, LRC `[mm:ss.xx]` parser/formatter, and lyrics-safe lossless rewriting via `MetadataWritePolicy` |
| Streaming & Transcoding | Unified cross-platform `AudioStream` (sub-ms O(1)/O(log N) native & resampled seeking across WAV/RF64, MP3, FLAC, Ogg-Vorbis), O(1)-RAM `AudioWriteStream` (`AudioWriteStreamOptions`), and `AudioTranscoder` |

## Benchmarks

**Historical measurement metadata:** The retained records identify Linux
x86_64, 4 vCPUs with AVX2+FMA, GCC 12.2.0, FFmpeg 4.4.2, and libmp3lame 3.100.
The exact run date and time, CPU model, RAM, Linux distribution/kernel, and
background CPU load were not preserved. These CPU-only results are historical
reference measurements, not controlled current benchmarks; GPU and VRAM are
not applicable.

All benchmarks below were measured on Linux x86_64 (4 vCPUs with AVX2+FMA,
GCC 12.2.0 `-O3`, compared against **FFmpeg 4.4.2** and **libmp3lame 3.100**)
using a 13-track real-world lossless stereo corpus totaling **195.0 seconds** of
audio: 12 official tracks from **EBU Tech 3253 SQAM** (44.1 kHz — violin, harp,
castanets, glockenspiel, harpsichord, female/male speech, Schubert piano, Orff
choir, R. Strauss orchestra, pop, rock) plus **Xiph Sintel** (48 kHz stereo and
60 s 48 kHz 5.1 surround).

Perceptual MP3 metrics were evaluated by decoding every encoded bitstream with
FFmpeg (`0` decode errors across all 134 MP3/FLAC outputs), time-aligning to the
reference WAV, and measuring Bark-band **NMR** (Noise-to-Mask Ratio, lower/more
negative is better), **Audible %** (fraction of active critical bands with
NMR > 0 dB, lower is better), **Pre-Echo** floor prior to sharp attacks (more
negative is cleaner), **SegSNR** (segmental SNR), **Global SNR**, **HF SNR**
(10–16 kHz), **UHF `sfb21` SNR** (16–20 kHz), and **Stereo Side SNR** (`L - R`).

### MP3 Perceptual Quality (`audio-io` vs `libmp3lame 3.100`)

13-track corpus average (EBU Tech 3253 SQAM + Xiph Sintel 48 kHz, 0 FFmpeg decode errors — **45/48 metrics won**, strictly lower bitrate in 6/6 modes, **8/8 clean sweeps** on CBR 128, CBR 192, and VBR q0):

| Mode | Encoder | Avg kbps ↓ | NMR (dB) ↓ | Audible ↓ | Pre-Echo (dB) ↓ | SegSNR (dB) ↑ | Global SNR ↑ | HF 10–16 kHz ↑ | Side SNR ↑ |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| **CBR 128** | **audio-io** | **128.6** | **-10.57** | **23.78%** | **-46.26** | **29.71** | **26.32** | **6.98** | **20.77** |
| | libmp3lame | 128.8 | -6.27 | 25.62% | -41.57 | 20.81 | 19.67 | 5.58 | 16.50 |
| **CBR 192** | **audio-io** | **192.9** | **-16.04** | **9.51%** | **-49.18** | **35.05** | **31.85** | **11.04** | **26.37** |
| | libmp3lame | 193.1 | -11.41 | 12.63% | -44.95 | 25.72 | 24.47 | 10.23 | 21.24 |
| **CBR 320** | **audio-io** | **321.5** | **-24.07** | **4.94%** | **-54.38** | **42.95** | **40.97** | 17.84 | **35.48** |
| | libmp3lame | 321.7 | -23.87 | 4.95% | -53.50 | 42.78 | 39.96 | **17.97** | 33.82 |
| **VBR q0** | **audio-io** | **226.0** | **-20.97** | **5.09%** | **-51.68** | **39.15** | **37.39** | **15.29** | **32.01** |
| | libmp3lame `-V0` | 229.8 | -17.91 | 5.89% | -51.18 | 35.40 | 34.79 | 15.12 | 28.01 |
| **VBR q4** | **audio-io** | **123.1** | **-10.69** | **19.04%** | **-48.17** | **29.34** | **26.33** | **9.55** | 20.65 |
| | libmp3lame `-V4` | 124.5 | -10.41 | 21.98% | -46.06 | 27.21 | 25.62 | 7.81 | **20.74** |
| **VBR q9** | **audio-io** | **58.7** | **-3.52** | 44.24% | **-42.83** | **22.96** | **19.81** | **0.98** | **14.21** |
| | libmp3lame `-V9` | 58.7 | -1.63 | **41.97%** | -39.68 | 17.51 | 16.28 | 0.00 | 12.68 |

### MP3 Adversarial Killer-Sample Benchmark (20 Tracks, Including `sfb21` 16–20 kHz)

Evaluated on an expanded 20-track adversarial corpus — 15 classic EBU Tech 3253
SQAM killer recordings (castanets, glockenspiel, harpsichord, bigband, speech,
guitar, quartet, triangle, brass, percussion) plus 5 synthetic stress signals
targeting sharp pre-echo clicks, `sfb21` 16–20 kHz cymbals, multi-partial tonal
warble, out-of-phase BMLD stereo, and dense applause transient clouds (**9/9
clean sweeps** on CBR 128, CBR 192, and CBR 320):

| Mode | Encoder | Avg kbps ↓ | NMR (dB) ↓ | Audible ↓ | Pre-Echo ↓ | SegSNR ↑ | Global SNR ↑ | HF 10–16k ↑ | UHF `sfb21` 16–20k ↑ | Side SNR ↑ |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **CBR 128** | **audio-io** | **128.6** | **-12.06** | **21.99%** | **-51.21** | **28.66** | **25.93** | **8.45** | **0.60** | **22.58** |
| | libmp3lame | 128.7 | -6.94 | 24.59% | -47.24 | 19.68 | 18.84 | 5.78 | 0.08 | 16.27 |
| **CBR 192** | **audio-io** | **192.9** | **-17.62** | **9.03%** | **-53.97** | **34.55** | **32.66** | **12.10** | **4.06** | **28.86** |
| | libmp3lame | 193.1 | -12.13 | 12.06% | -50.02 | 24.66 | 23.78 | 10.90 | 2.23 | 21.36 |
| **CBR 320** | **audio-io** | **321.6** | **-25.27** | **3.96%** | **-58.99** | **41.83** | **42.21** | **19.26** | **13.06** | **37.99** |
| | libmp3lame | 321.7 | -24.63 | 4.19% | -58.32 | 41.11 | 40.70 | 18.91 | 10.65 | 35.86 |
| **VBR q0** | **audio-io** | **217.3** | **-22.45** | **4.06%** | **-57.48** | **38.42** | **38.59** | 16.80 | 7.71 | **34.64** |
| | libmp3lame `-V0` | 224.0 | -19.37 | 4.88% | -56.68 | 36.87 | 37.22 | **17.28** | **9.72** | 31.63 |
| **VBR q4** | **audio-io** | **123.1** | -12.79 | 17.20% | **-54.07** | **27.46** | 25.00 | **11.73** | 0.29 | **21.76** |
| | libmp3lame `-V4` | 129.0 | **-12.97** | **16.03%** | -52.38 | 26.53 | **25.96** | 9.79 | **0.56** | 21.71 |
| **VBR q9** | **audio-io** | **59.0** | **-4.94** | 40.70% | **-49.06** | **20.50** | **18.07** | **1.11** | -0.01 | **15.34** |
| | libmp3lame `-V9` | 62.3 | -3.66 | **36.47%** | -45.95 | 16.12 | 16.28 | 0.00 | -0.01 | 12.74 |

### MP3 Throughput & ISO/IEC 11172-4 Decoder Accuracy (Single-Threaded, 180 s EBU SQAM Stream)

Measured single-threaded (`ffmpeg -threads 1`, best of 3 runs) on the
concatenated 180 s 44.1 kHz stereo EBU SQAM stream. Decode is reported both for
streaming frame decode (apples-to-apples with `ffmpeg -f null -`) and full-RAM
`AudioReader::readMemory` (which also includes allocating and zero-faulting a
fresh 63.5 MB float output vector):

| Mode | `audio-io` Encode (1T) | `libmp3lame 3.100` (1T) | Encode Speedup | `audio-io` Decode Stream (1T) | `audio-io` `readMemory` (1T) | `FFmpeg mp3float` (1T) | Decode Speedup |
|---|---:|---:|---:|---:|---:|---:|---:|
| CBR 128 | **124.9× RT** | 56.7× RT | **2.20×** | **805.5× RT** | 728.1× RT | 629.1× RT | **1.28×** |
| CBR 192 | **115.6× RT** | 53.9× RT | **2.14×** | **803.6× RT** | 636.2× RT | 576.1× RT | **1.39×** |
| CBR 320 | **108.2× RT** | 57.6× RT | **1.88×** | **640.6× RT** | 568.7× RT | 495.2× RT | **1.29×** |
| VBR q0 | **112.6× RT** | 64.4× RT | **1.75×** | **840.0× RT** | 620.9× RT | 579.7× RT | **1.45×** |
| VBR q4 | **129.0× RT** | 77.8× RT | **1.66×** | **1,018.1× RT** | 761.2× RT | 661.4× RT | **1.54×** |
| VBR q9 | **161.0× RT** | 113.0× RT | **1.43×** | **1,632.5× RT** | 971.7× RT | 821.1× RT | **1.99×** |

Decoder numerical compliance vs `FFmpeg mp3float` on 180 s bitstreams: **0-sample
gapless lag**, RMS difference **`1.78×10⁻⁶ – 1.83×10⁻⁶`** (4.8× stricter than
the ISO/IEC 11172-4 full-compliance ceiling of `8.80×10⁻⁶`), max sample
deviation `≤ 5.88×10⁻⁵`.

### FLAC Lossless Compression, Speed & RFC 9639 Conformance (Stereo & 5.1 Surround)

- **IETF RFC 9639 Official Conformance Testbench**: **64 / 64 (100%) subset
  streams passed** with full CRC-8, CRC-16, and MD5 verification; **11 / 11
  (100%) faulty streams cleanly rejected** with zero crashes (verified on both
  AVX2+FMA and portable scalar builds).
- All `audio-io` FLAC outputs were verified **100% bit-exact** (sample-for-sample
  PCM equality and STREAMINFO MD5) and validated with `ffmpeg -v error` (`0`
  errors). Decode is reported for both streaming `FlacCodec::decodePcmFrames`
  (with full CRC-8, CRC-16, and MD5 verification — apples-to-apples with
  `ffmpeg -f null -`) and full-RAM `FlacCodec::decodePcm`.

#### 180 s 16-bit 44.1 kHz Stereo EBU SQAM Stream

| Encoder | Ratio (% of PCM) ↓ | Encode 1T ↑ | Encode 4T ↑ | Decode Stream 1T ↑ | `decodePcm` 1T ↑ | Bit-Exact |
|---|---:|---:|---:|---:|---:|---|
| **audio-io FLAC L0** | **40.01%** | **621.7× RT** | **1,481.7× RT** | **1,055.7× RT** | 737.3× RT | Yes (100%) |
| **audio-io FLAC L3** | **37.37%** | **460.2× RT** | **1,353.6× RT** | **960.7× RT** | 675.8× RT | Yes (100%) |
| **audio-io FLAC L5 (default)** | **36.76%** | **353.8× RT** | **798.5× RT** | **772.0× RT** | 639.7× RT | Yes (100%) |
| **audio-io FLAC L7** | **36.40%** | 196.3× RT | **435.2× RT** | **810.2× RT** | 583.6× RT | Yes (100%) |
| **audio-io FLAC L8** | **36.33%** | 124.5× RT | **301.0× RT** | **786.4× RT** | 609.8× RT | Yes (100%) |
| FFmpeg FLAC `-compression_level 0` (1T) | 41.03% | 413.9× RT | — | 716.7× RT | — | Yes |
| FFmpeg FLAC `-compression_level 3` (1T) | 37.85% | 433.2× RT | — | 614.8× RT | — | Yes |
| FFmpeg FLAC `-compression_level 5` (1T) | 37.40% | 421.8× RT | — | 625.0× RT | — | Yes |
| FFmpeg FLAC `-compression_level 7` (1T) | 37.33% | 278.1× RT | — | 632.6× RT | — | Yes |
| FFmpeg FLAC `-compression_level 8` (1T) | 37.02% | 236.8× RT | — | 593.7× RT | — | Yes |

#### 60 s 16-bit 48 kHz 5.1 Surround (Xiph Sintel Master)

| Encoder | Ratio (% of PCM) ↓ | Encode 1T ↑ | Encode 4T ↑ | Decode Stream 1T ↑ | `decodePcm` 1T ↑ | Bit-Exact |
|---|---:|---:|---:|---:|---:|---|
| **audio-io FLAC L0** | **27.17%** | **249.0× RT** | **641.4× RT** | **344.3× RT** | 231.6× RT | Yes (100%) |
| **audio-io FLAC L5 (default)** | **24.56%** | **155.6× RT** | **379.0× RT** | **291.6× RT** | 209.7× RT | Yes (100%) |
| **audio-io FLAC L8** | **24.47%** | 75.9× RT | **186.4× RT** | **271.6× RT** | 207.9× RT | Yes (100%) |
| FFmpeg FLAC `-compression_level 0` (1T) | 28.09% | 168.6× RT | — | 290.9× RT | — | Yes |
| FFmpeg FLAC `-compression_level 5` (1T) | 25.14% | 148.8× RT | — | 223.4× RT | — | Yes |
| FFmpeg FLAC `-compression_level 8` (1T) | 25.06% | 85.2× RT | — | 204.6× RT | — | Yes |

On both stereo and 5.1 surround streams, `audio-io` **strictly dominates FFmpeg
FLAC on the speed-vs-ratio Pareto frontier**: **L0** beats FFmpeg L0 in both
size and single-threaded speed (**1.50× faster**), **L3** beats FFmpeg L5 in
both size (`37.37%` vs `37.40%`) and 1T speed (`460.2×` vs `421.8×`), **L5**
beats FFmpeg L8 in both size (`36.76%` vs `37.02%`) and 1T speed (**1.49×
faster**), **L8** compresses `0.69%` smaller than FFmpeg L8 while reaching
`301.0× RT` (4T), and streaming decode beats FFmpeg across every single level by
**1.18×–1.56×** while running full CRC-8, CRC-16, and MD5 verification.

### Kaiser-Sinc Resampler (Single-Threaded, AVX2+FMA vs `FFmpeg libswresample`)

| Conversion | `audio-io` Pure (1T, AVX2+FMA) | `audio-io` End-to-End (1T) | `FFmpeg libswresample` (1T) | Speedup (Pure) | Stopband Rejection (23 kHz → 44.1 kHz) |
|---|---:|---:|---:|---:|---:|
| 44.1 kHz → 48 kHz (180 s stereo) | **1,264.2× RT** | 805.7× RT | 849.9× RT | **1.49×** | **-104.21 dB** |
| 48 kHz → 44.1 kHz (150 s stereo) | **1,393.7× RT** | 820.2× RT | 713.1× RT | **1.95×** | **-104.21 dB** |

### Clean-Room Vorbis I & Live Streaming Benchmarks (Single-Threaded, GCC 12 `-O2`)

- **Decoder accuracy vs FFmpeg (`libvorbis` sources):** `2.78×10⁻⁸ – 3.17×10⁻⁸` RMS (`-150` to `-151 dB`, float32 machine epsilon) across mono, stereo (`q0`, `q5`, `q9`), and 5.1 surround with exact EOS granule frame counts.
- **Encoder interoperability:** Every encoded `.ogg` stream decodes cleanly with `ffmpeg -v error` (`0` errors/warnings) with `3.22×10⁻⁸ – 3.26×10⁻⁸` self-vs-FFmpeg RMS across mono and polar-coupled stereo (`q=0.10`, `0.50`, `0.85`).
- **Sustained 30 s 48 kHz stereo throughput (1T):** Vorbis encode `108.7× RT` (up to `316× RT` mono), Vorbis decode `247.0× RT`, O(1)-RAM `FlacStreamEncoder` L5 `128.0× RT`, `LiveAudioDecoder` Ogg-Vorbis 4 KB chunks `357.4× RT`.

### ARM64 Desktop Benchmarks (Windows on ARM, Snapdragon 7c Gen 2 @ 2.55 GHz, NEON)

Measured natively on a **Samsung Galaxy Book Go (Qualcomm Snapdragon 7c Gen 2, 8-core ARMv8-A, 3.6 GB RAM, Windows ARM64, LLVM-MinGW Clang 23.1.6)** against a native `aarch64-w64-mingw32-clang` build of **FFmpeg (`N-129410-g7deb6639f9`, `libmp3lame`, `flac`, `libswresample`)** — best of 3 runs, `-threads 1` for single-threaded baselines:

#### MP3 Throughput & ISO/IEC 11172-4 Accuracy (ARM64 NEON, 180 s EBU SQAM Music Stereo)

| Mode | `audio-io` Encode (1T) | `FFmpeg libmp3lame` (1T) | Encode Speedup | `audio-io` Decode Stream (1T) | `audio-io` `readMemory` (1T) | `FFmpeg mp3float` (1T) | Decode Speedup |
|---|---:|---:|---:|---:|---:|---:|---:|
| CBR 128 | **118.8× RT** | 50.5× RT | **2.35×** | **1,044.6× RT** | 833.5× RT | 522.2× RT | **2.00×** |
| CBR 192 | **113.7× RT** | 51.0× RT | **2.23×** | **840.4× RT** | 723.3× RT | 495.1× RT | **1.70×** |
| CBR 320 | **106.3× RT** | 44.4× RT | **2.39×** | **652.8× RT** | 552.3× RT | 469.2× RT | **1.39×** |
| VBR q0 | **111.4× RT** | 73.1× RT | **1.52×** | **898.7× RT** | 773.1× RT | 473.6× RT | **1.90×** |
| VBR q4 | **128.3× RT** | 87.8× RT | **1.46×** | **1,287.4× RT** | 1,001.9× RT | 545.0× RT | **2.36×** |
| VBR q9 | **158.3× RT** | 108.4× RT | **1.46×** | **1,665.7× RT** | 1,178.2× RT | 594.3× RT | **2.80×** |

- **ISO/IEC 11172-4 compliance (ARM64 NEON vs native ARM64 `FFmpeg mp3float`):** **0-sample gapless lag** (`0` sample count diff), RMS difference **`1.630×10⁻⁶ – 1.651×10⁻⁶`** (5.3× stricter than the `8.80×10⁻⁶` compliance ceiling), max sample deviation `≤ 5.95×10⁻⁵`.
- **MP3 perceptual quality on ARM64:** 0 FFmpeg decode errors across all 6 modes; on the 13-track Real-World EBU SQAM + Sintel corpus, `audio-io` leads `libmp3lame` by `+0.51 dB` to `+5.24 dB` Global SNR, `+1.56 dB` to `+9.36 dB` SegSNR (`CBR 192`: `36.71` vs `27.35 dB`), and lower Pre-Echo across all 6 modes; on the 20-track Adversarial Killer corpus, `audio-io` leads `libmp3lame` by up to `+9.62 dB` Global SNR (`CBR 192`: `32.77` vs `23.15 dB`), `+12.81 dB` SegSNR (`CBR 128`: `32.56` vs `19.75 dB`), and higher `sfb21` 16–20 kHz UHF fidelity at `CBR 192` (`7.62` vs `3.45 dB`) and `CBR 320` (`16.79` vs `12.49 dB`).

#### FLAC Lossless Compression, Speed & RFC 9639 Conformance on ARM64

- **IETF RFC 9639 Official Conformance Testbench (ARM64):** **64 / 64 (100%) `subset` streams passed** (sample-for-sample bit-exact match vs FFmpeg PCM plus full CRC-8, CRC-16, and MD5 verification), **11 / 11 (100%) `faulty` streams cleanly rejected**, and 5 / 11 `uncommon` edge streams decoded (`32 bps`, `768 kHz`, `15-bit`, `65535` block size, Rice order `15`, while mid-stream parameter changes or missing `fLaC` headers are explicitly rejected).

180 s 16-bit 44.1 kHz Stereo EBU SQAM Music Stream (ARM64 NEON):

| Encoder | Ratio (% of PCM) ↓ | Encode 1T ↑ | Encode 4T ↑ | Encode 8T ↑ | Decode Stream 1T ↑ | `decodePcm` 1T ↑ | Bit-Exact |
|---|---:|---:|---:|---:|---:|---:|---|
| **audio-io FLAC L0** | **28.65%** | **715.0× RT** | **1,637.8× RT** | **1,795.2× RT** | **1,266.1× RT** | 1,023.7× RT | Yes (100%) |
| **audio-io FLAC L3** | **27.07%** | **518.5× RT** | **1,104.0× RT** | **1,264.0× RT** | **1,103.1× RT** | 926.7× RT | Yes (100%) |
| **audio-io FLAC L5 (default)** | **26.73%** | 357.3× RT | **837.8× RT** | **957.9× RT** | **982.0× RT** | 834.3× RT | Yes (100%) |
| **audio-io FLAC L7** | **26.56%** | 176.9× RT | **393.8× RT** | **516.0× RT** | **899.4× RT** | 773.8× RT | Yes (100%) |
| **audio-io FLAC L8** | **26.52%** | 104.4× RT | **251.6× RT** | **327.5× RT** | **891.0× RT** | 742.4× RT | Yes (100%) |
| FFmpeg FLAC `-compression_level 0` (1T) | 29.77% | 467.2× RT | — | — | 860.3× RT | — | Yes |
| FFmpeg FLAC `-compression_level 3` (1T) | 27.49% | 402.3× RT | — | — | 666.2× RT | — | Yes |
| FFmpeg FLAC `-compression_level 5` (1T) | 27.31% | 361.5× RT | — | — | 603.3× RT | — | Yes |
| FFmpeg FLAC `-compression_level 7` (1T) | 27.30% | 250.4× RT | — | — | 620.1× RT | — | Yes |
| FFmpeg FLAC `-compression_level 8` (1T) | 27.21% | 220.2× RT | — | — | 584.9× RT | — | Yes |

60 s 16-bit 48 kHz 5.1 Surround (Xiph Sintel Master, ARM64 NEON):

| Encoder | Ratio (% of PCM) ↓ | Encode 1T ↑ | Encode 4T ↑ | Encode 8T ↑ | Decode Stream 1T ↑ | `decodePcm` 1T ↑ | Bit-Exact |
|---|---:|---:|---:|---:|---:|---:|---|
| **audio-io FLAC L0** | **33.49%** | **220.4× RT** | **417.4× RT** | **508.9× RT** | **362.6× RT** | 302.8× RT | Yes (100%) |
| **audio-io FLAC L5 (default)** | **30.23%** | **122.8× RT** | **256.7× RT** | **317.1× RT** | **300.2× RT** | 248.9× RT | Yes (100%) |
| **audio-io FLAC L8** | **30.11%** | 55.2× RT | **129.6× RT** | **168.9× RT** | **279.7× RT** | 238.3× RT | Yes (100%) |
| FFmpeg FLAC `-compression_level 0` (1T) | 34.09% | 114.2× RT | — | — | 266.2× RT | — | Yes |
| FFmpeg FLAC `-compression_level 5` (1T) | 31.21% | 97.0× RT | — | — | 184.8× RT | — | Yes |
| FFmpeg FLAC `-compression_level 8` (1T) | 31.10% | 59.2× RT | — | — | 176.3× RT | — | Yes |

On ARM64, **`audio-io` FLAC L3 beats FFmpeg FLAC L8 in both size (`27.07%` vs `27.21%`) and 1T encode speed (`518.5×` vs `220.2×`, `2.35×` faster)**, 8T encoding reaches up to **`1,795.2× RT`** stereo (`317.1× RT` on 5.1 surround L5), and streaming decode beats native ARM64 FFmpeg FLAC by **`1.36×–1.66×`** across all tested levels and channel counts.

#### Kaiser-Sinc Resampler, Vorbis I & Live Streaming on ARM64 (1T, 30–180 s Stereo)

| Benchmark | `audio-io` ARM64 (1T) | Reference / Stopband / Status |
|---|---:|---|
| Kaiser-Sinc Resampler `44.1 → 48 kHz` (180 s) | **591.2× RT** Pure NEON (`633.0× RT` E2E) | vs `448.3× RT` native `libswresample` (**1.32× faster**, **`-104.21 dB`** stopband at 23 kHz) |
| Kaiser-Sinc Resampler `48 → 44.1 kHz` (150 s) | **878.9× RT** Pure NEON (`718.8× RT` E2E) | vs `366.0× RT` native `libswresample` (**2.40× faster**, **`-104.21 dB`** stopband at 23 kHz) |
| `FlacStreamEncoder` L5 O(1)-RAM (30 s 48 kHz stereo) | **333.3× RT** | ARM64 NEON streaming FLAC encoder (`0.090 s`) |
| Clean-Room Vorbis I Decode (30 s 48 kHz stereo, `q=0.5`) | **200.2× RT** | `0` FFmpeg decode errors (`0.150 s`) |
| Clean-Room Vorbis I Encode (30 s 48 kHz stereo / mono, `q=0.5`) | **28.3× RT** stereo / **62.9× RT** mono | `0` FFmpeg `ffmpeg -v error` decode errors |
| `LiveAudioDecoder` Ogg-Vorbis 4 KB chunks (30 s 48 kHz stereo) | **215.6× RT** | Incremental push/pull streaming RX (`0.139 s`) |

## Supported formats

### WAV / RF64

Reading:

- Standard RIFF WAVE and **RF64** (`ds64` 64-bit chunk sizes for >4 GB audio)
- PCM: 8-, 16-, 24-, and 32-bit
- IEEE float: 32-bit and 64-bit in the decoder
- 1 to 8 channels with `WAVE_FORMAT_EXTENSIBLE` `dwChannelMask` parsing
- PCM sample rates from 8 kHz to 192 kHz
- `WAVE_FORMAT_PCM`, `WAVE_FORMAT_IEEE_FLOAT`, and `WAVE_FORMAT_EXTENSIBLE`
- In-memory decoding (`AudioReader::readMemory` / `readFormat(std::span)` / `readMetadata(std::span)`)
- Other or unknown compressed formats are not supported

Writing:

- 16-bit PCM, 24-bit PCM, and 32-bit IEEE float
- 1 to 8 channels; >2 channels automatically use `WAVE_FORMAT_EXTENSIBLE` and
  preserve `AudioFormat::channelMask` (defaulting to standard speaker layouts
  such as 5.1 `0x3F` or 7.1 `0x63F` when unset)

TPDF dithering can be used when writing 16- or 24-bit PCM.

### MP3

Reading:

- MPEG-1, MPEG-2, and MPEG-2.5 Layer III (8 kHz to 48 kHz, mono and stereo)
- CBR, ABR, and VBR streams with Xing/Info header and LAME/Lavc gapless
  delay/padding support
- Complete long, short (all 13 bands), and mixed-block decoding, including
  Mid/Side and intensity-stereo reconstruction
- 2-level O(1) Huffman lookup tables and batched AVX2+FMA / ARM64 NEON Lee DCT-32 / IMDCT36
- Automatic ID3v2 tag skipping and full-size `APIC` cover art reading
- In-memory decoding (`AudioReader::readMemory`) and runtime SIMD dispatch
  (AVX2+FMA, SSE2, ARM64 NEON, and portable scalar fallback)

Writing:

- MPEG-1, MPEG-2, and MPEG-2.5 Layer III
- CBR, average-bitrate (ABR), and perceptual-entropy VBR (`vbrQuality` 0–9)
- Mono and stereo with dynamic per-frame M/S vs L/R joint-stereo selection and
  Binaural Masking Level Difference (BMLD) coupling
- Psychoacoustic model with Schroeder Bark spreading, ISO 226 high-frequency
  ATH curve, Johnston Spectral Flatness Measure (SFM) tonality, short-block
  critical-band Bark-span normalization, rate-distortion water-filling bit
  allocation, SFB21/HF-protected perceptual NMR outer-loop noise shaping
  (`scalefac_scale=0/1`, `preflag`), RMS-gated short-block `subblock_gain`
  pre-echo suppression, and active 511-byte ISO bit reservoir across both CBR
  and VBR
- Sample rates: 8, 11.025, 12, 16, 22.05, 24, 32, 44.1, and 48 kHz
- MPEG-1 bit rates: 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224,
  256, and 320 kbit/s
- MPEG-2/2.5 bit rates: 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128,
  144, and 160 kbit/s
- Optional frame CRC protection and ID3v2.3 tags (UTF-8 input encoded as
  UTF-16 with BOM, plus `APIC` cover art frames; BWF metadata returns an error
  rather than being silently dropped)
- Default `Info` (CBR) / `Xing` (ABR/VBR) metadata frame with seek table and
  gapless delay/padding (`LAMEaio01`), configurable via `Mp3EncodeOptions`
- Incremental chunked streaming encoder (`AudioWriteStream` with `FileFormat::Mp3`)
  that patches the Xing/Info and gapless header on `close()`

The `encodeMp3()` convenience overload defaults to 320 kbit/s for MPEG-1 and
128 kbit/s for MPEG-2/2.5. `writeFile()` without an explicit quality uses
192 kbit/s for MPEG-1 and 128 kbit/s for MPEG-2/2.5. In `Mp3EncodeOptions`, a
bitrate of `0` selects a mode-specific default: CBR 320/128 kbit/s, ABR
192/128 kbit/s, and VBR maximum 320/160 kbit/s for MPEG-1 versus MPEG-2/2.5.
For VBR, `vbrQuality` ranges from `0` (highest quality / largest bit budget) to
`9` (smallest bit budget). For ABR, `bitrateKbps` sets the average-rate target
within the MPEG version's supported range.

### FLAC

Implemented containers:

- Native FLAC
- Ogg-FLAC

PCM limits:

- 1 to 8 channels (standard surround layouts: mono, stereo, 3.0, quad, 5.0, 5.1, 6.1, 7.1)
- 4 to 32 bits per sample
- Sample rates up to 1,048,575 Hz
- Up to 2^36 - 1 sample frames, as checked by the encoder
- Block sizes from 16 to 65,535 samples
- Compression levels `0` (fastest) through `8` (highest compression, default `5`)
- Up to 32 encoder threads with runtime-dispatched AVX2+FMA and ARM64 NEON LPC
  autocorrelation, 32-bit/64-bit integer residual kernels, Fixed estimator, and
  NEON stereo undecorrelation / float scaling

Implemented FLAC features:

- Vorbis comments
- PICTURE blocks
- SEEKTABLE
- Additional opaque metadata blocks
- PCM MD5 verification after decoding
- Frame-by-frame decoding through a callback
- Native FLAC and Ogg-FLAC packetization

The general `AudioReader`/`AudioWriter` API uses normalized `float` samples.
For lossless integer PCM, use `FlacCodec::encodePcm()` and
`FlacCodec::decodePcm()`.

## Requirements

- C++20
- CMake 3.21 or newer
- Windows (MSVC or LLVM-MinGW/Clang, x64 & ARM64), Linux (GCC or Clang, x86_64 & aarch64), or macOS (Clang, Apple Silicon & x64)

All platforms share the same native codecs, runtime AVX2+FMA/SSE2/ARM64-NEON/scalar SIMD
dispatch, magic-byte container detection, and unified cross-platform
`AudioStream` and `AudioWriteStream` implementations.

## Build

### Windows

The PowerShell build script auto-detects Visual Studio MSVC (or falls back automatically to `LLVM-MinGW` + `Ninja` when Visual Studio Build Tools are absent, including Windows ARM64), builds the library, runs the test suite, validates the installed CMake package with an independent consumer, installs the SDK, and creates a versioned ZIP package (`win-arm64` on ARM64, `win-x64` on x64). Generated files and timestamped logs are kept separate from source files.

Before configuring, it detects CMake caches that point to an earlier project or
build location. If the project was moved, only the affected generated build
directory is recreated automatically.

```powershell
.\build.ps1
.\build.ps1 -Configuration Debug
```

The default configuration is `Release`. Use `-Generator` to select an
alternative CMake generator. A custom audio corpus can be supplied through the
`AUDIO_IO_CORPUS_DIR` environment variable before running the script.

### Linux and macOS

```sh
BUILD_DIR="${TMPDIR:-/tmp}/audio-io-build"
cmake -S . -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DAUDIO_IO_BUILD_TESTS=ON \
  -DAUDIO_IO_BUILD_TOOLS=ON \
  -DAUDIO_IO_BUILD_EXAMPLES=ON
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure
cmake -DAUDIO_IO_SOURCE_DIR="$PWD" \
  -DAUDIO_IO_BUILD_DIR="$BUILD_DIR" \
  -DAUDIO_IO_CONFIG=Release \
  -P tests/package_consumer/validate.cmake
cmake --install "$BUILD_DIR" \
  --prefix "${TMPDIR:-/tmp}/audio-io-install"
cpack --config "$BUILD_DIR/CPackConfig.cmake" \
  -C Release -B "${TMPDIR:-/tmp}/audio-io-packages"
```

## CMake integration

When adding the source tree to another CMake project:

```cmake
include(FetchContent)
FetchContent_Declare(audio_io
    GIT_REPOSITORY https://github.com/Strg-Alt-Entf-0x00/audio-io.git
    GIT_TAG main
)
FetchContent_MakeAvailable(audio_io)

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
| `AUDIO_IO_BUILD_SHARED` | `ON` | Build `audio-io` as a shared library (`OFF` = static) |
| `AUDIO_IO_BUILD_TESTS` | `ON` | Build 19 deterministic CTest targets plus the optional corpus integration test |
| `AUDIO_IO_BUILD_TOOLS` | `ON` | Build the command-line converter and diagnostic tools |
| `AUDIO_IO_BUILD_EXAMPLES` | `ON` | Build the example programs |
| `AUDIO_IO_ENABLE_AVX2` | `ON` | Build isolated x86 AVX2/FMA kernels when supported; turn off for fallback validation |
| `AUDIO_IO_ENABLE_NEON` | `ON` | Build ARM64 AdvSIMD+FMA (NEON) kernels for MP3, FLAC, WAV, and resampler on AArch64 targets |
| `AUDIO_IO_ENABLE_WMF` | `OFF` | Enable optional Windows Media Foundation MFT backend (AAC/HE-AAC/WMA on Windows) |

The three build-component options above default to `OFF` when audio-io is
included as a subproject. `AUDIO_IO_ENABLE_AVX2` (on x86/x64) and
`AUDIO_IO_ENABLE_NEON` (on ARM64) remain enabled by default when the compiler and
target architecture support them. Disabling `AUDIO_IO_ENABLE_AVX2` uses the
scalar resampler and the MP3 SSE2 fallback on x86; disabling
`AUDIO_IO_ENABLE_NEON` forces portable scalar kernels on ARM64.

## Public C++ API

The installed public headers are:

- `include/audio_io/audio_format.h`
- `include/audio_io/audio_reader.h`
- `include/audio_io/audio_writer.h`
- `include/audio_io/audio_metadata.h`
- `include/audio_io/audio_stream.h`
- `include/audio_io/flac.h`
- `include/audio_io/ogg.h`
- `include/audio_io/vorbis.h`
- `include/audio_io/containers.h`
- `include/audio_io/codec_backend.h`
- `include/audio_io/live_stream.h`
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

Container detection inspects **magic bytes first** (`RIFF`/`RF64` WAVE, `fLaC`,
`OggS`, `ID3` / MPEG Layer III frame sync) and falls back to file extensions, so
extensionless or misnamed files decode reliably. In-memory overloads
(`readMemory`, `readFormat(std::span<const uint8_t>)`,
`readMetadata(std::span<const uint8_t>)`, and `AudioReader::detectFormat`)
support decoding directly from memory buffers without temporary files.

Supported path types:

- `std::filesystem::path`
- `std::string`
- `const char*`
- On Windows: `std::wstring` and `const wchar_t*`

Supported input formats (magic-byte detected or by extension `.wav`, `.wave`,
`.mp3`, `.flac`, `.oga`, `.ogg`).

`ReadOptions` can request a target sample rate and channel count after decoding:

```cpp
audio_io::ReadOptions options;
options.targetSampleRateHz = 48000;
options.targetChannelCount = 2;

auto data = reader.readFile("surround_51.flac", options);
```

Implemented channel conversions:

- Stereo to mono by arithmetic mean
- Mono to stereo by duplication
- Multi-channel surround (`3.0`, quad, `5.0`, `5.1`, `6.1`, `7.1`) to stereo or
  mono via unity-peak-safe **ITU-R BS.775** downmixing

Sample-rate conversion uses a zero-copy 64-tap Kaiser-windowed sinc resampler
with AVX2+FMA / ARM64 NEON acceleration (`-104.21 dB` stopband attenuation).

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

### AudioTranscoder

`AudioTranscoder` provides single-file and ordered batch conversion. It writes
to a temporary sibling file and publishes the completed output only after
encoding succeeds. Existing destinations are rejected by default; replacement
must be requested explicitly. Output formats are WAV, MP3, native FLAC,
Ogg-FLAC, and Ogg-Vorbis. Input support follows `AudioReader`, including
optional registered decoder backends.

Automatic mode streams compatible WAV, MP3, FLAC, and Ogg-Vorbis inputs when
metadata and conversion options permit it. Other conversions use a bounded
buffered path, which supports metadata, channel conversion, and the same
resampler as `AudioReader`. `maxBufferedBytes` limits the estimated peak memory
for this path; zero disables that limit. The estimate includes the source file,
decoded input PCM, and output PCM/encoding buffers, but is not a process-wide
memory quota. Metadata fields not represented by an output format cannot be
preserved by that format; successful results report those omissions in
`result.warning`.

```cpp
#include <audio_io/audio_transcoder.h>

audio_io::AudioTranscoder transcoder;
audio_io::AudioTranscodeRequest request;
request.sourcePath = "input.flac";
request.destinationPath = "output.mp3";
request.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Mp3;
request.options.mp3.bitrateKbps = 192;

auto result = transcoder.transcode(request);
if (result.status != audio_io::AudioTranscodeStatus::Succeeded) {
    // Handle result.message
}
```

Batch conversion processes requests in order and returns a result for each
request, continuing after individual failures. A `std::stop_token` supports
cooperative cancellation: streaming checks it between chunks, while buffered
decode and encode operations can only observe cancellation between phases.
Progress callbacks run synchronously on the calling thread and receive a
terminal `Completed`, `Failed`, or `Cancelled` stage for each processed job.
Exceptions thrown by a progress callback propagate to the caller.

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
- `channelMask` (`WAVE_FORMAT_EXTENSIBLE` / standard speaker bitmask, e.g. `0x3F` for 5.1, `0x63F` for 7.1)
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

`AudioStream` provides a unified cross-platform chunk-based decoder across
Windows, Linux, and macOS:

- Magic-byte container detection (`RIFF`/`RF64` WAVE, MP3, native FLAC, Ogg-FLAC)
- True incremental WAV/RF64 streaming (8/16/24/32-bit PCM & IEEE float32/64) with O(1) seeking
- True incremental MP3 streaming with Xing/Info gapless delay/padding trimming
- Native FLAC and Ogg-FLAC streaming with bounded decoded-ahead queue (`bufferChunks`)
- Optional stateful AVX2+FMA / ARM64 NEON resampling across chunk boundaries (reported sample rate,
  duration, positions, and seek targets refer to the resampled output)
- Position reporting and seeking (O(1) for WAV/RF64, frame-accurate for MP3,
  restart-and-skip for FLAC and resampled streams)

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

`AudioWriteStream` is also unified across Windows, Linux, and macOS and supports
**WAV** (16/24/32-bit, 1–8 channels with `WAVE_FORMAT_EXTENSIBLE` and patched
RIFF header on `close()`), **MP3** (incremental chunked encoding via
`Mp3StreamEncoder` with patched Xing/Info + gapless header on `close()`), and
**FLAC** (4–32 bit, 1–8 channels). Non-empty metadata is not supported by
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

`audio-io-cli` detects the source format automatically (magic bytes with
extension fallback) and selects the output format from the destination
extension:

```text
audio-io-cli convert <input> <output> [options]
audio-io-cli --help
```

Options:

- `--quality <value>`: MP3 CBR bit rate (kbps), WAV bit depth (16/24/32), or
  FLAC/Ogg-FLAC bit depth (4–32)
- `--vbr <0-9>`: Encode MP3 in VBR mode (`0` = highest quality, `9` = smallest)
- `--flac-level <0-8>`: FLAC compression level (`0` = fastest, `5` = default, `8` = best)
- `--vorbis-quality <q>`: Ogg-Vorbis quality (`-0.1` to `1.0`, default `0.5`)
- `--rate <Hz>`: Resample output to target sample rate
- `--channels <1|2>`: Convert channels (stereo ↔ mono or surround ITU-R BS.775 downmix)
- `--overwrite`: Overwrite output file if it already exists

Supported output extensions are `.wav`, `.wave`, `.mp3`, `.flac`, `.oga` (Ogg-FLAC),
and `.ogg` (Ogg-Vorbis). Without `--quality` or `--vbr`, `AudioWriter::writeFile()`
defaults apply: 192 kbit/s for MP3, 16-bit for WAV/FLAC, and `q=0.5` for Ogg-Vorbis.
Common metadata (including cover art and lyrics) is forwarded automatically.

## Project structure

```text
include/audio_io/
├── audio_format.h
├── audio_reader.h
├── audio_writer.h
├── audio_metadata.h
├── audio_stream.h
├── flac.h
├── ogg.h
├── vorbis.h
├── containers.h
├── codec_backend.h
├── live_stream.h
├── expected.h
└── export.h

src/
├── audio_reader.cpp
├── audio_writer.cpp
├── audio_stream.cpp
├── live_stream.cpp
├── common/           # Runtime CPUID / SIMD feature probe
├── container/        # Ogg (RFC 3533), ADTS, ISO-BMFF MP4/M4A, ICY
├── backend/          # CodecBackendRegistry & optional Windows WMF MFT
├── io/
├── resampler/
├── metadata/         # ID3v2 (+SYLT), RIFF/BWF, FLAC/Vorbis comments, LRC
├── wave/
├── flac/
├── vorbis/           # Clean-room Vorbis I decoder, encoder & fast MDCT
└── mp3/

tests/                # 19 deterministic suites plus optional corpus integration
tools/                # audio-io-cli, codec_benchmark, resampler_inspector, mp3 probes
tools-py/             # Source-table generators and provenance inventory
examples/             # read_audio_file, stream_and_resample
cmake/                # CMake package config and Windows DLL copy helper

build.ps1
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
and integration test programs. The Windows build script runs CTest as part of
the standard workflow; on Linux or macOS, use the test command shown in the
build instructions above.

The tests validate implementation behavior but do not guarantee complete
MPEG or FLAC interoperability with every encoder, container, and tag
combination.

The installed CMake package is checked with an independent consumer by the
Windows build script. On Linux or macOS, the validation command is included in
the build instructions above.

The corpus integration test decodes supported audio files recursively. CMake
uses `AUDIO_IO_CORPUS_DIR` when configured with `-D` or present in the
environment. A selected directory must contain at least one supported audio
file, and any decode failure fails the test. If no corpus is configured or
automatically available, CTest marks this test as skipped. Set
`AUDIO_IO_CORPUS_DIR` before configuring to use a custom corpus. The other
tests use synthetic data and do not require a corpus.

## Installation and packages

- The installed CLI is `bin/audio-io-cli` (`audio-io-cli.exe` on Windows).
- Public headers are installed under `include/audio_io/`.
- CMake package files are installed under `lib/cmake/audio-io/`.

On Windows, `bin/audio-io.dll` is the runtime library and `lib/audio-io.lib` is
the linker import library; both are required. On Linux and macOS, the runtime
library is installed under `lib/` with the platform's shared-library extension.

The Windows build workflow also creates a versioned ZIP package containing the
runtime library, CLI converter, import library, public headers, CMake package
files, and documentation. Tests, diagnostic tools, and examples are not
included in the SDK package.

## License

This project is distributed under the
[PolyForm Noncommercial License 1.0.0](LICENSE).

Private use, hobby projects, education, research, and other noncommercial uses
are permitted under the license. Commercial use is not permitted. A separate
license from the rights holder is required for commercial use. For commercial
licensing inquiries, contact the
[project owner](https://github.com/Strg-Alt-Entf-0x00).
See [Third-Party Notices](THIRD_PARTY_NOTICES.md) for dependency scope.
