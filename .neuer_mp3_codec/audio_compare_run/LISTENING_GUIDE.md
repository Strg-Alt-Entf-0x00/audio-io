# Listening guide

All files use 16 kHz mono audio.

## Speech

Input: `../example_wave/speech-welcome-constant-volume.wav`

- `current_speech_test.mp3` — current project encoder output
- `current_speech_test.wav` — FFmpeg decode of the current project MP3
- `speech_scale007.mp3` — older project output kept as a comparison
- `speech_scale007.wav` — FFmpeg decode of the older project MP3

## Music

Input: `../example_wave/music-rock.wav`

- `current_music_test.mp3` — current project encoder output
- `current_music_test.wav` — FFmpeg decode of the current project MP3
- `reference-lame-16k.mp3` — LAME reference output
- `reference-lame-16k.wav` — decoded LAME reference
- `music_scale007.mp3` — older project output kept as a comparison
- `music_scale007.wav` — FFmpeg decode of the older project MP3

The `.mp3` files are the files to play when checking encoder output. The
matching `.wav` files are uncompressed listening and comparison exports.

## Full corpus

The files named `corpus_<input-name>.mp3` and
`corpus_<input-name>.wav` are generated from every WAV in
`../example_wave/`. The corpus run completed successfully for all 21 inputs.

## Quality reports

- `quality_speech_raw.json` and `quality_speech_normalized.json` contain
	aligned time-domain, spectrum, clipping, loudness, and STOI metrics.
- `quality_music_raw.json` and `quality_music_normalized.json` contain the
	corresponding music reports.
- `decoder_agreement_project.json` and `decoder_agreement_speech.json`
	compare FFmpeg output with the independent local minimp3 decoder.

The minimp3 utility is built as `build/Release/minimp3_decode.exe`. FFmpeg
and minimp3 agree closely on the project streams, so the remaining quality
error is in the encoded MP3 rather than in FFmpeg decoding.

The project decoder now uses the local CC0 minimp3 scalar synthesis reference
for its QMF output. This fixes the former generic-Kaiser synthesis attenuation:
project-decoder correlation against minimp3 is now about `0.80` for music and
about `0.66` for speech. Small clipping remains in this internal decoder path,
so encoder quality reports continue to use FFmpeg/minimp3 outputs as the
external gate until requantizer/IMDCT scaling is corrected.

PESQ, POLQA, PEAQ, ViSQOL, mpg123, mpg321, VLC, and LAME executables are not
available in this environment and are reported as unavailable instead of
being treated as passed.

The normal project decoder processed the current music stream with zero frame
errors. The configured MSVC ASan linker ignored `/fsanitize=address`, so an
ASan result is not claimed here; a Clang/libFuzzer toolchain is still required
for a genuine sanitizer run.

Automated conformance coverage now includes MPEG-1/MPEG-2 side-info vectors,
Huffman vectors, 19 Release CTest cases across sample rates and valid bitrates,
and normalized ABX preparations under `abx_music/` and `abx_speech/`. The ABX
manifests use a fixed seed and randomized A/B labels; the listening decision
and hit-rate measurement remain human perceptual steps.