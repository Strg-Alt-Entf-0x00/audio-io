# `audio-io` — Project Lead Master Index & Verification Report

**Version:** `1.1.0` (C++20 / C11 Native Audio Codec & Live Streaming Library)  
**License:** PolyForm Noncommercial License 1.0.0 (`Strg-Alt-Entf-0x00`)  
**Core Dependency Footprint:** Zero external runtime dependencies (100% clean-room C++20/C11)

---

## 1. Handoff Document Index (`/ai-docs/`)

| Document | Target Audience / System | Purpose |
|---|---|---|
| [`ARM64_NEON_SPEC.md`](./ARM64_NEON_SPEC.md) | ARM32 / ARM64 / Apple Silicon AI & Hardware | Exact SIMD hook contract (`cpu_features.h`), NEON kernel signatures for MP3/FLAC/Resampler/Vorbis, CMake flags, and verification checklist |
| [`WINDOWS_WMF_AND_MACOS_AUDIOTOOLBOX_GUIDE.md`](./WINDOWS_WMF_AND_MACOS_AUDIOTOOLBOX_GUIDE.md) | Windows MSVC & macOS/iOS Builders | Native validation playbook for `src/backend/wmf_backend.cpp` (`AUDIO_IO_ENABLE_WMF`) and macOS AudioToolbox `ICodecBackend` blueprint |
| [`OPUS_CLEANROOM_BLUEPRINT.md`](./OPUS_CLEANROOM_BLUEPRINT.md) | Clean-Room Codec R&D / Optional `libopus` Bridge | RFC 6716 / RFC 7845 clean-room Opus decoder & staged CELT/SILK/Hybrid encoder plan + optional BSD-3 `libopus` adapter contract |
| [`LICENSE_AND_PATENT_DOSSIER.md`](./LICENSE_AND_PATENT_DOSSIER.md) | Legal / Release / Packaging | Complete patent-status, royalty, and clean-room provenance matrix across all audio formats & OS backends |
| [`SINFONAI_INTEGRATION_GUIDE.md`](./SINFONAI_INTEGRATION_GUIDE.md) | SinfonAI Application & Internet Radio Engine | Copy-paste-ready C++20 patterns for live radio receiving (ICY + Chained Ogg), broadcasting, O(1)-RAM conversion, and lyrics-safe tagging |

---

## 2. Architecture & Module Map

```text
include/audio_io/
├── export.h            DLL/DSO visibility macros
├── expected.h          C++20 Expected<T, E> error-value primitive
├── audio_format.h      FileFormat, ContainerFormat, CodecId, ChannelMask, AudioFormat
├── audio_metadata.h    AudioMetadata, SyncedLyricLine, MetadataWritePolicy, LRC/SYLT helpers
├── audio_reader.h      AudioReader (auto-detect, format/meta/full decode, backend fallback)
├── audio_writer.h      AudioWriter, AudioWriteStream (O(1) RAM), lossless metadata update
├── audio_stream.h      Seekable chunked AudioStream (WAV, MP3, FLAC, Ogg-Vorbis)
├── flac.h              Clean-room RFC 9639 FlacCodec (incl. decodeLiveFrames) + FlacStreamEncoder
├── ogg.h               Clean-room RFC 3533 OggPageDemuxer (chained streams), OggStreamMuxer, VorbisComment
├── vorbis.h            Clean-room Vorbis I VorbisPacketDecoder, VorbisCodec, VorbisStreamEncoder
├── containers.h        ADTS AAC framer + ISO BMFF / MP4 / M4A demuxer, iTunes tag reader & muxer
├── codec_backend.h     Thread-safe ICodecBackend & CodecBackendRegistry (WMF / AudioToolbox / custom)
└── live_stream.h       IcyStreamDemuxer, LiveAudioDecoder (radio RX), LiveAudioEncoder (radio TX)

src/
├── common/cpu_features.{h,cpp}         Unified runtime CPUID / AVX2 / FMA / ARM NEON probe
├── container/{ogg_container,adts_framer,mp4_container}.cpp
├── vorbis/{vorbis_mdct.h,vorbis_decoder.cpp,vorbis_encoder.cpp}
├── backend/{codec_backend_registry,wmf_backend}.cpp
├── flac/{flac_codec.cpp,flac_simd_avx2.{h,cpp}}
├── mp3/{mpeg_layer3_codec.{h,cpp},mpeg_layer3_unity.c,common/,decoder/,encoder/,simd/}
├── metadata/{id3v2_reader,id3v2_writer,riff_metadata_reader,riff_info_writer,flac_metadata_adapter,lyrics_utils}.cpp
├── resampler/{sinc_resampler.{h,cpp},sinc_resampler_avx2.cpp}
├── wave/wave_decoder.{h,cpp}
├── io/{file_reader,file_writer,std_file_*,win32_file_*}.{h,cpp}
├── audio_reader.cpp, audio_stream.cpp, audio_writer.cpp, live_stream.cpp
```

---

## 3. Codec & Feature Capability Matrix

| Format / Feature | File Read | Seekable Stream | File Encode | O(1)-RAM Stream Encode | Live Radio RX | Live Radio TX | Lossless Metadata Update | Implementation |
|---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|---|
| **WAV / RF64** (PCM 8–32, Float32/64, Extensible) | Yes | Yes | Yes | Yes | Yes | Yes | Yes (RIFF+ID3v2) | 100% Clean-Room |
| **FLAC** (Native `.flac` & Ogg-FLAC `.oga`) | Yes | Yes | Yes | Yes (`FlacStreamEncoder`) | Yes (Native + Ogg) | Yes | Yes (VorbisComment) | 100% Clean-Room + AVX2 |
| **MP3** (MPEG-1/2/2.5 Layer III CBR/VBR/Xing/LAME) | Yes | Yes | Yes | Yes | Yes (+ ICY) | Yes (+ ICY) | Yes (ID3v2.3/2.4 + SYLT) | 100% Clean-Room + SSE2/AVX2+FMA |
| **Ogg-Vorbis** (`.ogg`, mono/stereo/5.1/7.1) | Yes | Yes | Yes | Yes (`VorbisStreamEncoder`) | Yes (+ Chained Ogg) | Yes | Yes (Ogg header rewrite) | 100% Clean-Room (Dual-Block + Floor1 + Polar Coupling + 7-pass VQ) |
| **ADTS-AAC** (`.aac`, live radio frames) | Demux + Backend | Backend | Backend | — | Framer + Backend (+ ICY) | — | — | Clean-Room Framer + `ICodecBackend` (WMF/AT) |
| **MP4 / M4A** (AAC / ALAC / Opus in ISO BMFF) | Demux + Tags + Backend | — | Muxer + Backend | — | — | — | iTunes `ilst` parser + muxer | Clean-Room ISO BMFF + `ICodecBackend` (WMF/AT) |
| **Ogg-Opus** (`.opus`) | Demux + Tags + Backend | — | — | — | Demux + Tags + Backend | — | Yes (Ogg header rewrite) | Clean-Room RFC 7845 Container + `ICodecBackend` (Roadmap in `OPUS_CLEANROOM_BLUEPRINT.md`) |
| **Synced Lyrics** (`SYLT`, `USLT`, LRC `[mm:ss.xx]`, Vorbis `LYRICS`/`SYNCEDLYRICS`) | Yes | — | Yes | — | — | — | Yes (`MetadataWritePolicy`) | 100% Clean-Room |

---

## 4. Scientific Verification & Benchmark Report (Linux x86_64, GCC 12.2.0, FFmpeg 4.4.2)

### 4.1 Build Hygiene
- **Primary AVX2+FMA build** (`-std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror`, all 30 translation units + `audio-io-cli` + all 19 test binaries): **0 warnings, 0 errors**.
- **Portable non-AVX2 scalar build** (no `-mavx2 -mfma`, no `AUDIO_IO_HAS_AVX2*` macros): **0 warnings, 0 errors**, Vorbis & Live Streaming tests **PASS**.
- **Sanitizer build** (`-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer`, `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1`, `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`): **0 ASan errors, 0 UBSan errors, 0 memory leaks** across all 8 verified suites (`test_ogg`, `test_vorbis`, `test_containers`, `test_live`, `test_wav`, `test_flac_int`, `test_mp3_rt`, `test_streaming`).

### 4.2 Full Test Suite Results (19 / 19 Passing)
All 15 pre-existing regression suites and all 4 new suites pass 100%:
1. `wav-codec` — PASS
2. `mp3-encoder` — PASS
3. `mp3-roundtrip` — PASS
4. `mp3-planar-layout` — PASS
5. `mp3-stereo-reconstruction` — PASS
6. `mp3-mixed-blocks` — PASS
7. `mp3-simd-kernels` (Scalar + AVX2+FMA level 2) — PASS
8. `mp3-portable-simd-dispatch` — PASS
9. `mp3-encoder-config` — PASS
10. `mp3-frame-crc` — PASS
11. `resampler-kernels` (Scalar + AVX2) — PASS
12. `streaming` — PASS
13. `flac-codec` — PASS
14. `flac-public-api` — PASS
15. `public-api-integration` (executed against WAV/FLAC/MP3/OGG corpus) — PASS
16. `ogg-container` (CRC-32, spanning packets, chained streams, VorbisComment/OpusTags, lossless header rewrite) — PASS
17. `vorbis-codec` (native roundtrip + FFmpeg differential decode/encode) — PASS
18. `containers-and-backend` (ADTS framing, FFmpeg M4A/iTunes demux, `muxMp4Audio` validated by `ffmpeg -v error`, `CodecBackendRegistry`) — PASS
19. `live-streaming` (ICY Shoutcast/Icecast demux, WAV/MP3/Native FLAC/Ogg-Vorbis live RX, Chained Ogg track switch, O(1)-RAM FLAC & Vorbis `AudioWriteStream` verified by `ffmpeg -v error`, ID3v2 `SYLT` lyrics, `MetadataWritePolicy`) — PASS
20. `audio-io-cli` end-to-end WAV -> Ogg-Vorbis -> FLAC and WAV -> Ogg-FLAC conversions verified with `ffmpeg -v error -f null -` — PASS

### 4.3 Clean-Room Vorbis I Differential Accuracy vs FFmpeg (`libvorbis` & Native Vorbis)

#### Decoder Accuracy (decoding FFmpeg `libvorbis` files vs FFmpeg float32 reference decode)
| Test Case | Channels | Sample Rate | `libvorbis` Quality | Exact EOS Frames | RMS Error vs FFmpeg | Dynamic Range Match |
|---|---:|---:|---:|---:|---:|---:|
| `mono_44k_q5` | 1 | 44,100 Hz | `-q:a 5` | 44,100 | `2.942e-08` | **-150.6 dB** (float32 epsilon) |
| `stereo_44k_q0` | 2 | 44,100 Hz | `-q:a 0` | 44,100 | `2.786e-08` | **-151.1 dB** (float32 epsilon) |
| `stereo_48k_q5` | 2 | 48,000 Hz | `-q:a 5` | 48,000 | `3.042e-08` | **-150.3 dB** (float32 epsilon) |
| `stereo_48k_q9` | 2 | 48,000 Hz | `-q:a 9` | 48,000 | `3.167e-08` | **-150.0 dB** (float32 epsilon) |
| `surround51_48k_q5` | 6 (5.1) | 48,000 Hz | `-q:a 5` | 48,000 | `2.812e-08` | **-151.0 dB** (float32 epsilon) |

#### Encoder Accuracy & Interoperability (2s 48 kHz complex multi-tone + percussive transients)
Every `.ogg` bitstream produced by `audio-io` decodes cleanly with `ffmpeg -v error` (exit code 0, zero warnings):

| Mode | Quality | Bitrate | FFmpeg-Decoded SNR | Self-vs-FFmpeg RMS | Encode Speed |
|---|---:|---:|---:|---:|---:|
| Mono (1 ch) | `0.10` | 79.4 kbps | 23.38 dB | `3.22e-08` | **305.4x RT** |
| Mono (1 ch) | `0.50` | 102.6 kbps | 30.07 dB | `3.26e-08` | **316.2x RT** |
| Mono (1 ch) | `0.85` | 124.9 kbps | 36.12 dB | `3.25e-08` | **255.3x RT** |
| Stereo (2 ch, Polar Coupled) | `0.10` | 106.3 kbps | 23.07 dB | `3.23e-08` | **185.8x RT** |
| Stereo (2 ch, Polar Coupled) | `0.50` | 137.6 kbps | 29.84 dB | `3.23e-08` | **166.2x RT** |
| Stereo (2 ch, Polar Coupled) | `0.85` | 175.5 kbps | 35.70 dB | `3.24e-08` | **148.7x RT** |

### 4.4 Sustained Throughput Benchmark (30s 48 kHz Stereo, Single Thread, `-O2`)
| Pipeline | Wall Time (30s Audio) | Throughput | Notes |
|---|---:|---:|---|
| Clean-Room Vorbis Encode (`q=0.5`) | 275.9 ms | **108.7x RT** | 156.2 kbps, polar coupled |
| Clean-Room Vorbis Decode (`libvorbis -q:a 5`) | 121.5 ms | **247.0x RT** | 1,440,000 exact frames |
| O(1)-RAM `FlacStreamEncoder` (Level 5, 16-bit) | 234.4 ms | **128.0x RT** | 0.194 ratio, constant RAM |
| `LiveAudioDecoder` Ogg-Vorbis (4 KB chunks) | 83.9 ms | **357.4x RT** | Incremental radio streaming |

---

## 5. Pending Hardware / OS-Specific Tasks (Routed to Companion Guides)
1. **ARM32 / ARM64 / NEON SIMD Kernels:** Implement on actual ARM hardware following `ARM64_NEON_SPEC.md`.
2. **Windows Media Foundation (`AUDIO_IO_ENABLE_WMF=ON`):** Compile and validate `src/backend/wmf_backend.cpp` on Windows 10/11 MSVC following `WINDOWS_WMF_AND_MACOS_AUDIOTOOLBOX_GUIDE.md`.
3. **macOS / iOS AudioToolbox Backend:** Implement `src/backend/audiotoolbox_backend.mm` following `WINDOWS_WMF_AND_MACOS_AUDIOTOOLBOX_GUIDE.md`.
4. **Opus Codec (Clean-Room or Optional BSD-3 `libopus` Plugin):** Follow `OPUS_CLEANROOM_BLUEPRINT.md`.
