# Opus Codec Roadmap: Clean-Room RFC 6716 Blueprint & Optional `libopus` Adapter

## 1. Current State in `audio-io`

The container, framing, metadata, and live-streaming infrastructure for **Ogg-Opus (`.opus`, RFC 7845)** and **MP4-Opus (`Opus` sample entry)** is **already built and tested** in `audio-io`:
- `src/container/ogg_container.cpp`: parses `OpusHead` (channel count, pre-skip, input sample rate, output gain, mapping family) and `OpusTags` (`VorbisCommentFraming::Opus`), supports lossless `OpusTags` metadata rewrite (`rewriteOggMetadata`), and detects chained Ogg-Opus radio streams.
- `src/live_stream.cpp`: `LiveAudioDecoder` detects Ogg-Opus streams, parses `OpusHead`/`OpusTags`, tracks `opusPreSkip`, emits `FormatChanged`/`MetadataChanged` events, and routes Opus packets directly into the registered `ICodecBackend` for `CodecId::Opus`.
- `src/audio_reader.cpp`: `AudioReader` detects `.opus` files, reads format/metadata cleanly, and routes audio decoding through `CodecBackendRegistry` (`CodecId::Opus`).

---

## 2. Strategic Decision: Two-Track Path to World-Class Opus

Because **Opus (RFC 6716)** is actually **two completely separate codecs fused into one bitstream** (CELT MDCT music codec + SILK LPC/LTP speech codec + Hybrid crossover + Range Coder + 60+ pages of normative fixed-point tables), building a competitive clean-room Opus encoder is a multi-week dedicated engineering project. `audio-io` supports **both** an immediate zero-risk path AND a phased clean-room roadmap:

### Track A — Immediate Production Support via Optional `libopus` `ICodecBackend` (1 Day, BSD-3-Clause)
- `libopus` is **BSD-3-Clause** (royalty-free, patent-licensed under IETF RFC 6716 irrevocable patent grant, zero GPL/LGPL viral obligations — only requires a 3-line BSD attribution notice in `THIRD_PARTY_NOTICES.md` if bundled).
- Implement `src/backend/libopus_backend.cpp` guarded behind CMake option `AUDIO_IO_ENABLE_LIBOPUS=OFF` (opt-in, keeping core `audio-io` 100% zero-dependency by default):
  - Implements `ICodecBackend` for `CodecId::Opus`:
    - `decodePacket` / `decodeFile` using `opus_multistream_decode_float` (handles mono, stereo, 5.1, 7.1, pre-skip trimming, and RFC 7845 output gain `10^(gain / (20 * 256))`).
    - `encodePacket` using `opus_multistream_encode_float` (supports 2.5/5/10/20/40/60 ms frames, CBR/VBR/CVBR, music/speech/low-delay modes, 6–510 kbps).
  - Automatically unlocks full Ogg-Opus file read/write, MP4-Opus decode, AND live Ogg-Opus Internet Radio RX/TX immediately!

### Track B — Clean-Room RFC 6716 Opus Implementation Roadmap (100% Own IP)
If full 100% proprietary clean-room ownership of Opus is desired later, build in **4 strictly testable stages** verified against the official IETF RFC 6716 `opus_testvectors` (required to pass `opus_compare` quality metric `Q >= 0.0`!):

#### Stage 1: Normative Range Coder & TOC Parser (`src/opus/opus_range_coder.h`, `opus_toc.h`)
- Implement RFC 6716 §4.1 arithmetic range decoder/encoder (`rng`, `val`, renormalization, `ec_dec_icdf`, `ec_dec_bits`, raw bits from end of packet).
- Implement RFC 6716 §3.1 TOC byte parser (config 0..31 -> SILK / Hybrid / CELT, bandwidth NB/MB/WB/SWB/FB, frame sizes 2.5..60 ms, stereo flag, frame count codes 0..3, padding).
- Unit-test bit-exact roundtrip against synthetic range-coded streams and RFC 6716 test vectors.

#### Stage 2: Clean-Room CELT-Only Decoder & Encoder (`src/opus/celt_decoder.cpp`, `celt_encoder.cpp`)
- **Why CELT first?** Internet Radio music streams (`>= 64 kbps`, 48 kHz stereo) use **CELT Fullband** almost exclusively!
- Components (RFC 6716 §4.3):
  - Reuse/extend `src/vorbis/vorbis_mdct.h` for CELT's mixed-radix MDCT (`N = 120, 240, 480, 960` = `2^k * 3 * 5`!).
  - Coarse & fine band energy coding (21 eBands at 48 kHz).
  - Pyramid Vector Quantization (PVQ, CWRS combinatorial indexing) + band folding & pitch postfilter.
  - Stereo intensity & dual-stereo coding.
- **Verification:** Decode all CELT RFC 6716 test vectors -> pass `opus_compare` vs reference `libopus` (`SNR > 60 dB`).

#### Stage 3: Clean-Room SILK Decoder (`src/opus/silk_decoder.cpp`)
- Required to decode **all** arbitrary `.opus` files and low-bitrate speech radio streams (`6–48 kbps`):
  - LSF (Line Spectral Frequency) decoding & stabilization -> LPC synthesis filter (10th/16th order).
  - Pitch lag + LTP (Long-Term Prediction) filter + excitation pulse decoding.
  - 8/12/16/24 kHz -> 48 kHz internal resampler (reuse `src/resampler/sinc_resampler.h` or normative 2x/3x polyphase IIR).
  - Hybrid mode: sum upsampled SILK (0–8 kHz) + CELT high-band (8–20 kHz) with exact 5 ms delay compensation.
- **Verification:** Decode ALL 12 official RFC 6716 test vectors (`testvector01..12`) with `opus_compare` PASS!

#### Stage 4: Clean-Room SILK + Hybrid Encoder (`src/opus/silk_encoder.cpp`, `opus_encoder.cpp`)
- Speech/music classifier (tonality + spectral flux) -> automatic SILK/Hybrid/CELT mode switching.
- Open-loop pitch search, noise-shaped quantization (NSQ), psychoacoustic bit allocation across eBands.
- Differential validation against `libopus` across 24 / 64 / 96 / 128 / 192 kbps.

---

## 3. Clean Plug-In Interface (Zero Refactoring Needed)

Whichever track is active (Track A `libopus` backend OR Track B clean-room), registration is a single call:
```cpp
audio_io::CodecBackendRegistry::instance().registerBackend(
    std::make_shared<MyOpusBackend>());
```
No changes to `AudioReader`, `AudioWriter`, `LiveAudioDecoder`, `LiveAudioEncoder`, or `OggPageDemuxer` are required.
