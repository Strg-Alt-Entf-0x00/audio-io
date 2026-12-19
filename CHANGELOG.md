# Changelog

Notable project changes are recorded here. Changes remain under `Unreleased`
until a version is formally released.

## [Unreleased]

### Changed

- Standardize the Windows build, test, installation, and ZIP packaging
  workflow; add automated Windows, Linux, and macOS validation.
- Validate the supported macOS x86_64 and ARM64 targets with CI builds, tests,
  installed-package consumers, and ZIP packaging.
- Compare normalized CMake build-cache paths case-insensitively on Windows to
  avoid discarding a valid build tree when path casing differs.
- Keep generated outputs separate from source files and retain build logs with
  timestamped CPU-profile names.
- Organize automated tests under `tests/unit/` and the installed-package
  consumer under `tests/package-consumer/`; keep MP3 round-trip outputs in the
  build tree instead of the source root.
- Support static package generation on MSVC and resolve the `Threads`
  dependency for installed static-package consumers on non-Windows platforms.
- Reject negative or out-of-range synchronized-lyrics timestamps before
  writing the 32-bit ID3v2 SYLT timestamp field.
- Remove the unused third-party marker inventory script; it was not part of
  the build or release workflow and did not establish legal provenance.
- Separate the synthetic codec benchmark from general tools, give it an
  independent CMake option, and isolate round-trip files in a unique temporary
  directory.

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
- **O(1) / O(log N) sub-millisecond random-access seeking across all streaming formats & resampled playback:**
  - **Resampled `AudioStream::seek()`** (`StreamingSincResampler::seekToOutputFrame()`):
    jumps directly to exact input frame `max(0, center - 31)` instead of decoding and
    resampling from 0:00 — `0.00` bit-exact diff vs sequential playback in `0.10 ms`
    median on 60 s 44.1→48 kHz streams.
  - **FLAC `FlacCodec::decodePcmFramesFromSample()`**: uses `SEEKTABLE` and/or
    bounded interpolation + binary search with full CRC-8 + CRC-16 frame verification
    over `MappedFile` — `0.62 ms` median (with `SEEKTABLE`) / `0.84 ms` (without
    `SEEKTABLE`), `0.00` bit-exact diff.
  - **MP3 `AudioStream::seek()`**: lazy 64 KiB streaming `Mp3SeekIndex` +
    `Mp3Decoder::resetForSeek()` + 10-frame bit-reservoir/filterbank pre-roll —
    `0.76 ms` (CBR) / `1.18 ms` (VBR) median, `0.00` bit-exact diff, exact gapless
    alignment.
  - **Ogg-Vorbis `AudioStream::seek()`**: pre-parses the 3 Vorbis headers once at
    `open()` (never re-parsing codebooks on seek), runs `O(log N)` CRC-32-verified
    Ogg page bisection + `VorbisPacketDecoder::resetSynthesis()` + exact page-granule
    alignment — `0.75 ms` median, `0.00` bit-exact diff.
- **O(1)-RAM format & metadata scanning** for `Mp3Codec::readFormat(filePath)`,
  `VorbisCodec::readFormat(filePath)`, and `VorbisCodec::readMetadata(filePath)`
  (streaming 64 KiB frame scan / header + tail granule lookup without loading full
  audio files into RAM).
- **Vorbis MDCT/IMDCT SIMD acceleration** (`src/vorbis/vorbis_mdct_avx2.cpp` with
  AVX2+FMA and `src/vorbis/vorbis_mdct_neon.cpp` with AArch64 NEON) + O(1)-RAM
  `AudioWriteStreamOptions` (streaming metadata, Ogg-FLAC, MP3 CBR/VBR/ABR, Vorbis
  quality/bitrate, and streaming channel remixing in `AudioTranscoder`).
- **Deterministic fuzzing, short-file edge-case & long-file seeking suite**
  (`tests/fuzz/test_fuzz_hardening.cpp`, CTest target `fuzz-and-seek-hardening`):
  1..4097-frame edge matrix across WAV/FLAC/MP3/Vorbis (native + resampled),
  60 s native + 44.1→48 kHz random-access seeking latency & bit-exactness checks,
  and 448 deterministic mutation/truncation + NaN/Inf fuzz cases.
- **First-class 32-bit x86 (`Win32` / `i686`) support** across `CMakeLists.txt`,
  `build.ps1`, `.github/workflows/ci.yml`, Win32 file I/O (64-bit `LARGE_INTEGER`
  offsets & safe `size_t` guards), and AVX2+FMA / Scalar SIMD kernels (verified on
  Linux `i686` via `qemu-i386` and Windows 32-bit `MinGW-w64` + WMF under `-Werror`).
- **FLAC 8-wide 32-bit AVX2+FMA encode fast path & deferred Fixed predictor**
  (`src/flac/flac_simd_avx2.{h,cpp}`, `src/flac/flac_codec.cpp`): L1-resident
  `int32_t` LPC residual, folding, and 3-parameter Rice evaluation on x86/x64 AVX2
  (`201.9× RT` L5 at `-0.75%` smaller file size than `flac 1.4.2 -5` and `+48%`
  faster / `-2.15%` smaller than `FFmpeg 5.1.9 -5` on EBU SQAM; `248.4× RT` L4;
  `100%` bit-exact verified against `flac -d`).
- **Ogg-Vorbis encoder overhaul & O(N²) streaming fix** (`src/vorbis/vorbis_encoder.cpp`):
  5-pass multi-alphabet direct-VQ Residue 1 coding, tonality-adaptive Floor 1,
  Bark masking + MDCT-normalized Terhardt ATH, dead-zone quantization (`-50%` to
  `-70%` bitrate, lower LSD than `libvorbis 1.3.7` at `q=0.5`/`q=0.7`), and
  16,384-frame chunked PCM slicing (`34.1×` speedup on 300 s stereo streams:
  `192.7× RT` vs `oggenc 1.4.2` `70.0× RT` at `7.37 MiB` Peak RSS).
- **MP3 12–16 kHz psychoacoustic & RD quantizer tuning**
  (`src/mp3/encoder/mpeg_layer3_psychoacoustic_model.h`, `mpeg_layer3_quantizer.h`):
  EBU SQAM VBR V2 achieves `64.1× RT` (`1.98×` faster than `LAME 3.100`),
  `+4.27 dB` higher SNR, `+4.77 dB` higher SegSNR, and lower overall & 12–16 kHz
  LSD (`3.41 / 4.28 dB` vs `LAME 4.09 / 4.68 dB`).
- **O(1)-RAM WAV scanning, streaming `audio-io-cli`, and ABI symbol visibility hardening**
  (`src/wave/wave_decoder.cpp`, `src/metadata/riff_metadata_reader.cpp`,
  `tools/audio_converter.cpp`, `CMakeLists.txt`): `audio-io-cli` now routes
  conversions through `AudioTranscoder` (`7.37–8.81 MiB` Peak RSS on 300 s / 53 MB
  stereo WAV — `10–11×` less RAM than `FFmpeg`), and hidden default ELF/Mach-O
  visibility reduced exported dynamic symbols in `libaudio-io.so` by `61%`
  (`637 → 249`).

### Fixed

- Added `-municode` link flags for MinGW Unicode (`wmain`) executables
  (`audio-io-cli`, `audio-io-example-read`) and avoided the Windows UAC
  installer-detection heuristic (`"patch"` in `"dispatch"`) on
  `audio-io-mp3-portable-dispatch-test` via `OUTPUT_NAME`.
- Sanitized non-finite / extreme PCM floats and clamped residue magnitude before
  integer conversion in `src/vorbis/vorbis_encoder.cpp` (eliminating signed-integer
  negation UB on NaN/Inf inputs found by the fuzz suite under UBSan).
- Hardened `build.ps1` (`vswhere` lookup), `AUDIO_IO_HAS_NEON` portable scalar
  guards (`wave_decoder.cpp`, `mpeg_layer3_psychoacoustic_model.h`),
  `tests/package_consumer/validate.cmake` (`CMAKE_INSTALL_LIBDIR`),
  `tools/CMakeLists.txt` (`PROJECT_SOURCE_DIR`), strict ISO C11 `-Wpedantic` in
  `tests/mp3/test_simd_kernels.c`, and expanded `.github/workflows/ci.yml` to cover
  Linux x64 AVX2, portable scalar (`AVX2=OFF`), Linux ARM64 (`ubuntu-24.04-arm`),
  and Windows WMF.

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
