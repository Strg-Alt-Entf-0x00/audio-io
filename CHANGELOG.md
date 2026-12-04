# Changelog

Notable project changes are recorded here. Changes remain under `Unreleased`
until a version is formally released.

## [1.0.0]

### Added

- Native WAV/RF64, MP3 (MPEG-1/2/2.5 Layer III), and FLAC/Ogg-FLAC encoders and
  decoders with zero external runtime codec dependencies.
- High-quality MP3 encoder psychoacoustic pipeline: Schroeder Bark spreading,
  calibrated Terhardt ATH, Binaural Masking Level Difference (BMLD) M/S stereo
  coupling, dynamic per-frame M/S vs L/R selection, polyphase-aligned 3-zone
  transient detection, short-block `subblock_gain` pre-echo suppression,
  rate-distortion water-filling bit allocation, perceptual NMR outer-loop noise
  shaping, and 511-byte ISO bit reservoir across both CBR and VBR modes.
- High-speed MP3 decoder with 2-level O(1) Huffman lookup tables, branchless
  64-bit BSWAP bitstream reader, batched AVX2+FMA Lee DCT-32 synthesis and
  dual-lane IMDCT36, achieving ISO/IEC 11172-4 compliance (`1.8×10⁻⁶` RMS vs
  FFmpeg `mp3float`) at up to `694× RT` single-threaded.
- Runtime-dispatched AVX2+FMA / SSE2 / scalar SIMD kernels for MP3, FLAC LPC
  autocorrelation and exact integer residuals, and zero-copy 64-tap
  Kaiser-windowed sinc resampling (`>1,140× RT` 1T, `-104.21 dB` stopband).
- Native FLAC and Ogg-FLAC support with configurable compression levels `0–8`
  (default `5`), multi-threaded encoding, 1–8 channel surround support, MD5
  verification, and lossless integer PCM + metadata APIs.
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
  `libmp3lame 3.100` and `FFmpeg 4.4.2` on the EBU Tech 3253 SQAM and Xiph
  Sintel 48 kHz (stereo + 5.1 surround) corpus.

### Changed

- Batched `Mp3Codec::encodeBuffer()` into 256-frame streaming chunks to unlock
  full cross-frame bit-reservoir banking and transient lookahead.
- Organized tests, developer tools, and examples by purpose and removed local
  path assumptions from public test/tool sources.
- Documented codec scope (WAV/RF64, MP3, FLAC/Ogg-FLAC) and PolyForm
  Noncommercial 1.0.0 licensing.
