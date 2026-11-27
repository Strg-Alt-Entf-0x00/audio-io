# Cross-Codec Trace Workflow

The native encoder and the local LAME reference emit independent CSV traces.
The LAME changes live only under `.reference_codes/lame-master`; no LAME source
or implementation is part of the MPEG Layer III encoder.

## Native trace

```powershell
$env:MPEG_LAYER3_TRACE = "$PWD\audio_compare_run\native.csv"
& "$PWD\build\tests\Release\test_wav_corpus.exe" `
  "$PWD\example_wave\speech-welcome-constant-volume.wav" `
  "$PWD\audio_compare_run\native.mp3"
Remove-Item Env:MPEG_LAYER3_TRACE
```

The native trace is versioned and records PCM-derived subband energy, MDCT
energy and peak, psycho-threshold energy, gain, scalefactors, and bitstream
allocation.

## LAME reference trace

```powershell
$env:LAME_TRACE = "$PWD\audio_compare_run\lame.csv"
& "$PWD\.reference_codes\lame-master\output\x64\Release\lame.exe" `
  --silent -b 128 `
  "$PWD\example_wave\speech-welcome-constant-volume.wav" `
  "$PWD\audio_compare_run\lame.mp3"
Remove-Item Env:LAME_TRACE
```

LAME analysis tracing is opt-in through `LAME_TRACE`. The adapter reads LAME's
existing internal analysis structures and writes numeric observations only.

## Compare

```powershell
python .\mpeg_layer3\tools\compare_stage_traces.py `
  .\audio_compare_run\native.csv `
  .\audio_compare_run\lame.csv `
  --field block_type `
  --field mdct_energy `
  --field mdct_peak `
  --field global_gain `
  --field scalefac_scale `
  --field part2_3_length
```

The report identifies the first matching frame/granule/channel key whose
selected value drifts beyond tolerance. LAME's psycho-threshold values are
not directly comparable until their unit scaling is normalized.