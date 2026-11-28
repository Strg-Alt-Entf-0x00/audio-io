# Changelog

Notable project changes are recorded here. Changes remain under `Unreleased`
until a version is formally released.

## [Unreleased]

### Added

- Native FLAC and Ogg-FLAC support, including FLAC-specific PCM and metadata
  APIs.
- A command-line converter for conversions between the supported WAV, MP3,
  FLAC, and Ogg-FLAC formats.
- CMake install and package exports, plus a Windows ZIP package.
- An optional external-corpus integration test configured through
  `AUDIO_IO_CORPUS_DIR`.

### Changed

- Organized tests, developer tools, and examples by purpose.
- Removed fixed corpus filenames and local path assumptions from the public
  test and tool sources.
- Documented the supported codec scope as WAV, MP3, and FLAC/Ogg-FLAC. MP4,
  M4A, and AAC support is not planned.
- Replaced the previous license with PolyForm Noncommercial 1.0.0.
- Rewrote the README in English to describe the current implementation.
