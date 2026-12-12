# Legal, Patent & License Provenance Dossier (`audio-io`)

> **Disclaimer:** Technical engineering reference based on public patent expiration dates and standard open-source license texts — not formal legal counsel. Consult an IP attorney prior to commercial distribution.

**Project License:** `PolyForm Noncommercial License 1.0.0` (Copyright `Strg-Alt-Entf-0x00`).  
**Core Rule:** Every byte compiled into default `libaudio-io` (WAV, MP3, FLAC, Ogg, Vorbis, ADTS/MP4 containers, ID3v2/RIFF/VorbisComment metadata, Sinc Resampler, Live Radio streaming) is **100% original clean-room code** written directly from public specifications with **zero external runtime libraries** and **zero GPL/LGPL contamination**.

---

## 1. Format-by-Format Patent & Ownership Matrix

| Format / Standard | Patent Status (2026+) | Core `audio-io` Status | External Notice Required? | Notes |
|---|---|---|---|---|
| **WAV / RF64 / PCM** | Unencumbered / expired | 100% Clean-Room | None | Industry standard RIFF/EBU Tech 3306 |
| **MP3 (ISO/IEC 11172-3)** | **All patents expired** (April 2017 worldwide) | 100% Clean-Room | None | Safe for own decoder & encoder |
| **FLAC (RFC 9639)** | Royalty-free / unencumbered | 100% Clean-Room | None | Standardized IETF RFC 9639 |
| **Ogg (RFC 3533)** | Royalty-free / unencumbered | 100% Clean-Room | None | Public container specification |
| **Vorbis I (Xiph Spec)** | Royalty-free / unencumbered | 100% Clean-Room | None | Public specification; clean-room decoder & encoder verified to `2.8e-8` RMS vs `libvorbis` |
| **Opus (RFC 6716 / 7845)** | Royalty-free (IETF irrevocable patent grant) | Container Clean-Room; Codec via `ICodecBackend` | None (unless opting into BSD-3 `libopus`, which requires 3-line BSD notice) | Safe for clean-room or BSD-3 `libopus` |
| **ADTS / MP4 / M4A Container (ISO 14496-12)** | Container format is unencumbered | 100% Clean-Room Demuxer & Muxer | None | Container framing only; no AAC DSP inside core |
| **AAC / HE-AAC (ISO 14496-3)** | **Active patent pools** (Via LA / MPEG LA for HE-AAC v1/v2 & encoders in some jurisdictions; AAC-LC core largely expired, HE-AAC/USAC still active) | Delegated to OS `ICodecBackend` (WMF / AudioToolbox) | None (OS vendor already holds the license!) | **Best practice:** never ship your own AAC/HE-AAC encoder; let Windows WMF / macOS AudioToolbox handle it |
| **ALAC (Apple Lossless)** | Apache-2.0 open source (2011), royalty-free | Delegated to OS `ICodecBackend` (WMF / AudioToolbox) | None via OS backend | Clean-room decoder is also legally safe if ever desired |
| **WMA (Windows Media Audio)** | Proprietary Microsoft codec | Delegated to Windows WMF `ICodecBackend` | None (OS-provided on Windows) | Never reimplement clean-room |

---

## 2. Why OS Backends (`WMF` / `AudioToolbox`) Solve Proprietary Codecs Cleanly

1. **Zero Patent Exposure:** Microsoft (Windows 10/11 Media Foundation) and Apple (macOS/iOS AudioToolbox) have already paid the patent pool licenses for AAC-LC, HE-AAC v1/v2, ALAC, and WMA on every user's device. Calling their system APIs dynamically links OS DLLs/frameworks — your binary never ships patented codec code.
2. **Zero License Contamination:** No FFmpeg LGPL/GPL dynamic linking gymnastics, no `libfdk-aac` non-free redistribution restrictions.
3. **100% Clean Fallback:** On Linux/embedded platforms without WMF or AudioToolbox, `audio-io` still natively handles **WAV, FLAC, Ogg-FLAC, MP3, and Ogg-Vorbis** (both local files and live Internet Radio RX/TX) with **zero dependencies**, and cleanly accepts any user-registered `ICodecBackend` (such as an opt-in BSD-3 `libopus` or system GStreamer/FFmpeg bridge if desired by the host app).

---

## 3. Clean-Room Provenance Verification Rules for Contributors
- All normative mathematical constants (e.g., Vorbis I Floor 1 `kFloor1FromDbLookup[256]`, MP3 ISO 11172-3 Huffman/scalefactor tables, Ogg CRC-32 polynomial `0x04C11DB7`, FLAC CRC-8/CRC-16 polynomials) are derived solely from published public specifications (ISO/IEC 11172-3, RFC 3533, RFC 9639, Xiph Vorbis I Spec).
- Never copy source code from GPL/LGPL libraries (`libmp3lame`, `libmad`, `mpg123`, `FFmpeg`, `libavcodec`, `libvorbis`) into `audio-io` core.
- External tools (`ffmpeg`) are invoked **only** out-of-process inside differential unit tests (`tests/vorbis/test_vorbis_codec.cpp`, `tests/containers/test_adts_mp4_backend.cpp`) to mathematically validate bitstream interoperability.
