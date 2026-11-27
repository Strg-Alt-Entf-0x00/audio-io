# Audio validation status

Date: 2026-09-08

## Artifact layout

The root directory keeps only the canonical references, this status file, and
the latest complete validation sets. Each generated set uses one ISO timestamp
and the same stem for all related files:

- `.mp3` — encoded elementary stream
- `.wav` — independent FFmpeg decode for listening/comparison
- `.csv` — forensic encoder trace
- `.f32` — project-decoder float output

Older experiments are preserved under
`archive/2026-09-08_experiments/` with timestamped legacy names.

## Rejected project outputs

The following files are rejected as unusable listening output. They are retained only as debugging artifacts:

- `baseline-current.mp3`
- `music-analysis-reversed.mp3`
- `music-analysis-reversed.wav`
- `music-analysiswindow.mp3`
- `music-analysiswindow.wav`
- `music-antialias.mp3`
- `music-longonly.mp3`
- `music-longonly.wav`
- `music-noreservoir-gain214.mp3`
- `music-noreservoir.mp3`
- `music-noreservoir.wav`
- `music-shortfix.mp3`

## Passing external reference

- `reference-lame-16k.mp3`
- `reference-lame-16k.wav`

Measured reference comparison:

- SNR: 23.560 dB
- Correlation: 0.999041
- RMS error: 0.013843
- Clipping fraction: 0
- Log-spectrum MAE: 5.511 dB

The project outputs do not meet this quality level. Formal MP3 recognition by ffprobe/ffmpeg is not considered sufficient.

## Current validation sets

### Release autopilot measurement (2026-09-09)

The Release encoder passes all 19 configured CTest cases. Fresh artifacts are
`autopilot_release_music.mp3` and `autopilot_release_speech.mp3`, with FFmpeg
decodes beside them. The music report is measured against the LAME reference;
the speech report is measured against its actual source WAV.

- Music: SNR -2.340 dB, correlation 0.127995, clipping fraction 0.000516,
  log-spectrum MAE 12.106 dB, STOI 0.579411.
- Speech: SNR -2.182 dB, correlation 0.173571, clipping fraction 0.000050,
    log-spectrum MAE 11.877 dB, STOI 0.802233 after loudness normalization.

### Music

- `2026-09-08_05-47-54_music_16k_scalefac06_threshold20.mp3`
- `2026-09-08_05-47-54_music_16k_scalefac06_threshold20.wav`
- `2026-09-08_05-47-54_music_16k_scalefac06_threshold20.csv`
- `2026-09-08_05-47-54_music_16k_scalefac06_threshold20.f32`

Measured against `reference-lame-16k.wav`:

- SNR: -0.544 dB
- Correlation: 0.141727
- Clipping fraction: 0
- Log-spectrum MAE: 10.329 dB

### Speech

- `2026-09-08_05-47-54_speech_constant_16k_scalefac06_threshold20.mp3`
- `2026-09-08_05-47-54_speech_constant_16k_scalefac06_threshold20.wav`
- `2026-09-08_05-47-54_speech_constant_16k_scalefac06_threshold20.csv`
- `2026-09-08_05-47-54_speech_constant_16k_scalefac06_threshold20.f32`

Measured against `speech-welcome-constant-volume.wav`:

- SNR: -0.966 dB
- Correlation: 0.047233
- Clipping fraction: 0
- Log-spectrum MAE: 8.807 dB

## Current blocker

The project encoder is not audio-correct. The main unresolved areas are the analysis filterbank/MDCT transform contract, quantizer/rate control, and MPEG side-data semantics. No project-generated file in this directory should be presented as a finished listening sample until the objective comparison gate passes.
