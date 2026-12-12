# Windows Media Foundation (WMF) & macOS AudioToolbox Backend Guide

`audio-io` keeps its core 100% clean-room and zero-dependency while providing a thread-safe packet-level `ICodecBackend` plugin registry (`include/audio_io/codec_backend.h`). All container demuxing/muxing (**ADTS**, **ISO-BMFF MP4/M4A**, **Ogg**) remains 100% owned by `audio-io`'s clean-room layer; optional OS backends only decode/encode raw codec packets (**AAC/HE-AAC**, **WMA**, **ALAC**) with **zero extra licensing fees** to the application developer.

---

## Part 1: Windows Media Foundation (WMF) — Validation Playbook

### 1.1 Already Implemented
- `include/audio_io/codec_backend.h` — `IAudioPacketDecoder`, `IAudioPacketEncoder`, `ICodecBackend`, `CodecBackendRegistry`
- `src/backend/codec_backend_registry.cpp` — thread-safe singleton registry (auto-registers WMF inside `CodecBackendRegistry::instance()` when compiled with `AUDIO_IO_ENABLE_WMF=1`)
- `src/backend/wmf_backend.cpp` — direct packet-level Win32 COM / `IMFTransform` (MFT) backend (no black-box `IMFSourceReader`!):
  - **AAC / HE-AAC / HE-AACv2 packet decoding** (`CLSID_CMSAACDecMFT`, strips ADTS via `audio-io`'s `AdtsStreamFramer`, passes 12-byte `HEAACWAVEINFO` + `AudioSpecificConfig`, negotiates `MFAudioFormat_Float`, handles `MF_E_TRANSFORM_STREAM_CHANGE` for SBR/PS rate doubling)
  - **WMA packet decoding** (`CLSID_CWMADecMediaObject`)
  - **AAC-LC packet encoding** (`CLSID_AACMFTEncoder`, exposes `AudioSpecificConfig` via `extradata()` ready for `audio_io::containers::muxMp4Audio`)
  - Thread-local COM guard (`CoInitializeEx(nullptr, COINIT_MULTITHREADED)` tolerant of `RPC_E_CHANGED_MODE` on STA UI threads) + one-time `MFStartup(MF_VERSION, MFSTARTUP_LITE)`
- `CMakeLists.txt` — option `AUDIO_IO_ENABLE_WMF` (default `OFF`, opt-in; links `mfplat`, `mfuuid`, `wmcodecdspuuid`, `ole32`)

### 1.2 Why Validation Must Run on Real Windows
Linux containers cannot compile Win32 COM / Media Foundation headers (`mfapi.h`, `mftransform.h`, `wmcodecdsp.h`, `wrl/client.h`). Validate on Windows 10/11 with MSVC 2022 (x64 & x86):

```powershell
cmake -S . -B build-win64 -G "Visual Studio 17 2022" -A x64 `
  -DAUDIO_IO_ENABLE_WMF=ON -DAUDIO_IO_BUILD_TESTS=ON -DAUDIO_IO_BUILD_TOOLS=ON
cmake --build build-win64 --config Release --parallel
ctest --test-dir build-win64 -C Release --output-on-failure
```

### 1.3 Windows Validation Checklist
1. **COM Threading Safety:** Call `AudioReader::readFile("sample.m4a")` from:
   - An STA UI thread (`CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)` — e.g., Win32/Qt/WinUI main thread) -> verify `RPC_E_CHANGED_MODE` does not fail or prematurely call `CoUninitialize()`.
   - A fresh MTA worker thread -> verify `ThreadComGuard` initializes COM and `CoCreateInstance(CLSID_CMSAACDecMFT, ...)` succeeds.
2. **Format Matrix (generate test clips with `ffmpeg`):**
   - `ffmpeg -f lavfi -i sine=440:d=2 -c:a aac -b:a 192k test.m4a` -> verify `AudioReader::readFile("test.m4a")` demuxes via `audio-io`'s ISO-BMFF parser, reads iTunes tags (`©nam`, `©ART`, `©alb`, `covr`), and decodes via WMF MFT to Float32 PCM (SNR > 45 dB).
   - `ffmpeg -f lavfi -i sine=440:d=2 -c:a aac -f adts test.aac` -> verify `LiveAudioDecoder` frames ADTS chunks + ICY metadata and decodes via WMF MFT.
   - **HE-AAC / SBR (48–64 kbps Internet Radio):** verify `MF_E_TRANSFORM_STREAM_CHANGE` re-selects `MFAudioFormat_Float` and updates `format_.sampleRateHz` (e.g., 24 kHz -> 48 kHz) and `format_.channelCount`.
3. **AAC-LC Encode -> M4A Mux Roundtrip:**
   - Create encoder via `CodecBackendRegistry::instance().createEncoder(CodecId::Aac)`, encode 2s 48 kHz stereo PCM, wrap packets + `extradata()` with `audio_io::containers::muxMp4Audio(...)`, and verify the resulting `.m4a` with `ffmpeg -v error -i out.m4a -f null -`.
4. **32-bit x86 MSVC Build:**
   - Also configure `-A Win32 -DAUDIO_IO_ENABLE_WMF=ON` and verify `/W4` zero warnings and all 19 CTest targets pass.

---

## Part 2: macOS / iOS AudioToolbox Backend Blueprint

When building on Apple platforms (`APPLE`), implement `src/backend/audiotoolbox_backend.cpp` (pure C++20 linking `-framework AudioToolbox -framework CoreFoundation`, no Objective-C required) following the exact same packet-level `ICodecBackend` architecture:

### 2.1 Architecture
1. **Packet Decoder (`AudioConverterNew` + `AudioConverterFillComplexBuffer`):**
   - Supports `CodecId::Aac` (`kAudioFormatMPEG4AAC`, `kAudioFormatMPEG4AAC_HE`, `kAudioFormatMPEG4AAC_HE_V2` with `kAudioConverterDecompressionMagicCookie` set from `config.extradata`) and `CodecId::Alac` (`kAudioFormatAppleLossless` with ALAC magic cookie).
   - Output `AudioStreamBasicDescription`: interleaved 32-bit `kAudioFormatLinearPCM | kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked`.
   - Works identically for both M4A files (via `audio-io`'s `demuxMp4Audio`) and live ADTS-AAC Internet Radio streams (via `audio-io`'s `AdtsStreamFramer` inside `LiveAudioDecoder`).
2. **Hardware-Accelerated AAC-LC Packet Encoder (`AudioConverterNew`):**
   - Output `kAudioFormatMPEG4AAC` with `kAudioConverterEncodeBitRate = config.bitrateKbps * 1000`.
   - Query `kAudioConverterCompressionMagicCookie` after initialization and extract the `AudioSpecificConfig` for `extradata()` (directly compatible with `muxMp4Audio` and `buildAdtsHeader`).
3. **Registration:**
   - Register `audio_io::backend::createAudioToolboxBackend()` inside `CodecBackendRegistry::CodecBackendRegistry()` in `src/backend/codec_backend_registry.cpp` under `#if defined(__APPLE__) && defined(AUDIO_IO_ENABLE_AUDIOTOOLBOX)`.

### 2.2 CMake Snippet for Apple
```cmake
option(AUDIO_IO_ENABLE_AUDIOTOOLBOX "Enable optional macOS/iOS AudioToolbox codec backend" OFF)
if(APPLE AND AUDIO_IO_ENABLE_AUDIOTOOLBOX)
    target_sources(audio-io PRIVATE src/backend/audiotoolbox_backend.cpp)
    target_compile_definitions(audio-io PRIVATE AUDIO_IO_ENABLE_AUDIOTOOLBOX=1)
    target_link_libraries(audio-io PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
endif()
```
