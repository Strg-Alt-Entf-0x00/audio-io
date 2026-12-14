# Changelog

Notable project changes are recorded here. Changes remain under `Unreleased`
until a version is formally released.

## [Unreleased]

### Changed

- Standardize the Windows build, test, installation, and ZIP packaging
  workflow; add automated Windows and Linux validation.
- Keep generated outputs separate from source files and retain build logs with
  timestamped CPU-profile names.

### Added

- Added the `AudioTranscoder` API for single-file and ordered batch conversion
  to WAV, MP3, FLAC, Ogg-FLAC, and Ogg-Vorbis. Automatic mode prefers streaming
  and falls back to bounded buffering; requests support resampling, progress,
  cooperative cancellation, metadata warnings, and explicit existing-output
  policies.
- Full **ARM64 (AArch64 NEON / AdvSIMD+FMA)** SIMD acceleration across MP3,
  FLAC, Kaiser-Sinc Resampler, and WAV (MSVC ARM64 `<arm64_neon.h>`, Clang, and
  GCC compatible, zero warnings under `-Wall -Wextra -Wpedantic -Werror`):
  - **MP3 Encoder & Decoder NEON kernels** (`src/mp3/simd/mpeg_layer3_simd_neon.{h,c}`,
    `mpeg_layer3_psychoacoustic_model.h`): circular polyphase analysis filterbank
    with 4-wide DCT-32 Type-III, 4-subband forward MDCT-36, NEON `pow3/4` &
    scalefactor quantization, `band_sq_err`, fused radix-4 + 4-wide NEON 512-pt
    psychoacoustic FFT & Johnston SFM `log2f`, batched Lee DCT-32 synthesis with
    `vst2q_f32` stereo interleaving, and runtime dispatch `MPEG_LAYER3_SIMD_NEON`
    (`106.3×–158.3× RT` 1T encode — `1.46×–2.39×` faster than native ARM64
    `libmp3lame`; `652.8×–1,665.7× RT` 1T streaming decode; `1.63×10⁻⁶–1.65×10⁻⁶`
    RMS vs FFmpeg `mp3float`).
  - **FLAC Codec NEON kernels** (`src/flac/flac_simd_neon.{h,cpp}`,
    `src/flac/flac_codec.cpp`): fused 16-lag & 8-lag `float64x2_t` FMA LPC
    autocorrelation, 16-sample `int32_t` & 64-bit `vmlal_s32` LPC residuals,
    L1-resident 32-bit `foldAndSumResiduals32Neon` & `evalRiceSums3_32Neon`,
    NEON Fixed 0..4 order estimator, `vuzp1q_s32`/`vst2q_s32` stereo
    un-decorrelation, exact `int32 ↔ float` conversion, `FlacStreamEncoder`
    NEON acceleration (`333.3× RT` L5), and `vqmovn_s32` LE16 MD5 packing (up to
    `1,795.2× RT` 8T stereo encode, `1,266.1× RT` 1T streaming decode, **64/64
    IETF RFC 9639 subset** + **11/11 faulty** conformance on ARM64).
  - **Kaiser-Sinc Resampler & WAV NEON kernels** (`src/resampler/sinc_resampler_neon.cpp`,
    `src/wave/wave_decoder.cpp`): 4-accumulator `vfmaq_f32` kernels (`mono`,
    `stereo`, specialized 5.1/7.1 & generic multi-channel), NEON stereo↔mono
    conversion, and 16-sample unrolled PCM-to-float WAV decoding (`591.2×–878.9× RT`
    1T pure resampler, `1.32×–2.40×` faster than native ARM64 `FFmpeg libswresample`
    at `-104.21 dB` stopband rejection).
- `AUDIO_IO_ENABLE_NEON` CMake option (`ON` by default on ARM64), automatic
  `LLVM-MinGW` + `Ninja` fallback and RAM-aware parallelism in `build.ps1`, and
  architecture-accurate CPack ZIP naming (`win-arm64` / `win-x64`).

### Fixed

- Added `-municode` link flags for MinGW Unicode (`wmain`) executables
  (`audio-io-cli`, `audio-io-example-read`) and avoided the Windows UAC
  installer-detection heuristic (`"patch"` in `"dispatch"`) on
  `audio-io-mp3-portable-dispatch-test` via `OUTPUT_NAME`.

## [1.1.0]

### Added

- **Clean-room RFC 3533 Ogg container (`include/audio_io/ogg.h`):** Push-based
  `OggStreamDemuxer` with CRC-32 validation, spanning packets, capture-pattern
  resync, multiplexed streams, and chained live radio streams; streaming
  `OggStreamMuxer`; VorbisComment/OpusTags parser & builder with base64
  `METADATA_BLOCK_PICTURE`; lossless `rewriteOggMetadata()`.
- **Clean-room Xiph Vorbis I codec (`include/audio_io/vorbis.h`):**
  - Full Vorbis I decoder (`VorbisPacketDecoder`, `VorbisCodec`, `AudioStream`
    streaming & seeking) supporting Floor 0/1, Residue 0/1/2, polar coupling,
    block sizes 64–8192, and 1–8 channels. Matches FFmpeg/`libvorbis` to
    `2.78×10⁻⁸ – 3.17×10⁻⁸` RMS (float32 machine epsilon) at `247× RT` (1T).
  - Clean-room Vorbis I encoder (`VorbisStreamEncoder`, `AudioWriter::encodeVorbis`,
    `AudioWriteStream`, `audio-io-cli --vorbis-quality`) with dual block sizes
    (256/2048), transient lookahead, Bark-spaced Floor 1, square-polar stereo
    coupling, and 7-pass balanced-ternary VQ Residue 1 (`109×–316× RT` 1T,
    `3.2×10⁻⁸` self-vs-FFmpeg RMS, zero FFmpeg decode warnings).
- **Live Internet Radio streaming (`include/audio_io/live_stream.h`):**
  Network-free push/pull `LiveAudioDecoder` & `LiveAudioEncoder` with Shoutcast/
  Icecast ICY in-band metadata demuxing, Chained-Ogg track-switch events,
  `FlacCodec::decodeLiveFrames()` for arbitrary mid-stream FLAC/Ogg-FLAC frames,
  and incremental WAV/MP3/FLAC/Ogg-Vorbis/ADTS pipelines (`357× RT` Ogg-Vorbis RX).
- **True O(1)-RAM `FlacStreamEncoder`:** Incremental streaming Native & Ogg-FLAC
  encoding (`128× RT` 1T at level 5) wired into `AudioWriteStream` with patched
  STREAMINFO (exact total frames, frame-size bounds, and PCM MD5) on `close()`.
- **ADTS, ISO-BMFF MP4/M4A & Pluggable Codec Backend (`containers.h`, `codec_backend.h`):**
  Clean-room ADTS framer, MP4/M4A demuxer (AAC/ALAC/Opus/FLAC/MP3 + fragmented
  MP4), iTunes `ilst` metadata parser, fast-start M4A muxer, thread-safe
  `CodecBackendRegistry`, and opt-in Windows Media Foundation MFT backend
  (`AUDIO_IO_ENABLE_WMF`) for AAC/HE-AAC/WMA.
- **Synced lyrics & conflict-safe metadata editing (`audio_metadata.h`):**
  `SyncedLyricLine`, ID3v2 binary `SYLT` reader & writer, LRC `[mm:ss.xx]`
  parser/formatter (`parseLrcLyrics`, `formatLrcLyrics`), and
  `MetadataWritePolicy` for lyrics-safe `updateMetadataLossless()` across MP3,
  FLAC, WAV, Ogg-Vorbis, and Ogg-Opus.
- **Centralized runtime CPU/SIMD feature probe (`src/common/cpu_features.h`)**
  with x86/x64 AVX2/FMA detection and ARM32/ARM64 NEON dispatch hooks.
- **4 new CTest suites** (`ogg-container`, `vorbis-codec`, `containers-and-backend`,
  `live-streaming` — 19 suites total, verified clean under ASan + UBSan).

### Changed

- FLAC Vorbis comment reading now replaces invalid UTF-8 bytes in vendor and
  comment values so legacy text does not prevent decoding otherwise valid audio.
  Metadata writes continue to require valid UTF-8.
- The random audio-reader fuzz runner now recognizes positive Windows NTSTATUS
  crash codes and keeps its temporary corpus when a crash or timeout is found.
- Decoupled `ContainerFormat` and `CodecId` in `AudioFormat` alongside
  `FileFormat` for clean container/codec introspection.
- `.ogg` output in `AudioWriter` / `audio-io-cli` now encodes Ogg-Vorbis while
  `.oga` encodes Ogg-FLAC.

## [1.0.0]

### Added

- Native WAV/RF64, MP3 (MPEG-1/2/2.5 Layer III), and FLAC/Ogg-FLAC encoders and
  decoders with zero external runtime codec dependencies.
- High-quality MP3 encoder psychoacoustic pipeline: Schroeder Bark spreading,
  ISO 226 high-frequency ATH curve, Johnston Spectral Flatness Measure (SFM)
  tonality, short-block critical-band Bark-span normalization, Binaural Masking
  Level Difference (BMLD) M/S stereo coupling, dynamic per-frame M/S vs L/R
  selection, polyphase-aligned 3-zone transient detection, RMS-gated short-block
  `subblock_gain` pre-echo suppression, rate-distortion water-filling bit
  allocation, SFB21/HF-protected perceptual NMR outer-loop noise shaping with
  `bw^0.75` RD priority, AVX2+FMA 8-subband forward MDCT-36 / scalefactor
  quantization / distortion kernels, and 511-byte ISO bit reservoir across both
  CBR and VBR modes (`108×–161× RT` 1T — `1.43×–2.20×` faster than
  `libmp3lame 3.100`).
- High-speed MP3 decoder with 2-level O(1) Huffman lookup tables, branchless
  64-bit BSWAP bitstream reader, end-to-end zero-subband skipping across
  M/S, antialias, IMDCT36, and batched AVX2+FMA Lee DCT-32 + fused stereo
  interleaved polyphase synthesis, achieving ISO/IEC 11172-4 compliance
  (`1.8×10⁻⁶` RMS vs FFmpeg `mp3float`) at `641×–1,633× RT` streaming 1T
  (`1.28×–1.99×` faster than `FFmpeg mp3float`).
- Runtime-dispatched AVX2+FMA / SSE2 / scalar SIMD kernels for MP3, FLAC
  encoder 8-lag unrolled LPC autocorrelation / 16-sample exact integer
  residuals / fused 8-byte sliced CRC-16 + MD5 / AVX2 stereo decorrelation, and
  zero-copy 64-tap Kaiser-windowed sinc resampling (`1,264×–1,394× RT` 1T,
  `-104.21 dB` stopband).
- Native FLAC and Ogg-FLAC support with configurable compression levels `0–8`
  (default `5`, `L8` accelerated `2.0×` via 8-lag AVX2+FMA autocorrelation,
  16-sample residual unrolling, and targeted 14-bit QLP refinement),
  multi-threaded encoding (up to `1,482× RT` 4T), 1–8 channel surround support,
  MD5 verification, **100% IETF RFC 9639 conformance** (`64/64` subset streams
  passed with full CRC-8/CRC-16/MD5, `11/11` faulty streams cleanly rejected),
  and streaming decode up to `1,056× RT` stereo / `344× RT` 5.1 surround
  (`1.18×–1.56×` faster than FFmpeg FLAC).
- RF64 (`ds64`) 64-bit WAV decoding, `AudioFormat::channelMask` speaker-layout
  preservation, and unity-peak-safe ITU-R BS.775 multi-channel downmixing
  (`3.0`–`7.1` → Stereo/Mono).
- ID3v2.3 `APIC` cover art encoding and full-file cover art reading (`>64 KB`),
  magic-byte container sniffing (`AudioReader::detectFormat`), and in-memory
  `std::span<const uint8_t>` overloads (`readMemory`, `readFormat`,
  `readMetadata`).
- Unified cross-platform `AudioStream` (incremental WAV/RF64/MP3 + bounded-queue
  FLAC) and `AudioWriteStream` (WAV, incremental chunked MP3 with Xing/gapless
  header patching, and FLAC) across Windows, Linux, and macOS.
- Command-line converter (`audio-io-cli`) with `--vbr <0-9>`,
  `--flac-level <0-8>`, `--rate <Hz>`, `--channels <1|2>`, `--quality`, and
  `--overwrite`.
- CMake install and package exports (`audio-io::audio-io`), Windows ZIP SDK
  packaging, and 15-suite CTest coverage including optional external-corpus
  testing via `AUDIO_IO_CORPUS_DIR`.
- Reproducible benchmark tables in `README.md` comparing `audio-io` against
  `libmp3lame 3.100` and `FFmpeg 4.4.2` across the EBU Tech 3253 SQAM, Xiph
  Sintel 48 kHz (stereo + 5.1 surround), and 20-track adversarial killer-sample
  corpora.

### Changed

- Batched `Mp3Codec::encodeBuffer()` into 256-frame streaming chunks to unlock
  full cross-frame bit-reservoir banking and transient lookahead.
- Organized tests, developer tools, and examples by purpose and removed local
  path assumptions from public test/tool sources.
- Documented codec scope (WAV/RF64, MP3, FLAC/Ogg-FLAC) and PolyForm
  Noncommercial 1.0.0 licensing.
