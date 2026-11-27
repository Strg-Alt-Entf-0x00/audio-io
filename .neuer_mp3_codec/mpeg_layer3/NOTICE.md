# NOTICE — Conceptual Sources

This project is a clean-room implementation of MPEG Audio Layer III
(ISO/IEC 11172-3 / 13818-3). No source code was copied or transcribed
from any existing implementation.

The following publications and resources were consulted **conceptually**
to understand the algorithms and data structures:

## Standards (algorithms/formulas only, not normative reference C code)
- ISO/IEC 11172-3:1993 — "Coding of moving pictures and associated audio
  for digital storage media at up to about 1.5 Mbit/s — Part 3: Audio"
- ISO/IEC 13818-3:1995 — "Generic coding of moving pictures and associated
  audio information — Part 3: Audio"

## Academic Papers
- D. Pan, "A Tutorial on MPEG/Audio Compression", IEEE MultiMedia, 1995
- T. Painter & A. Spanias, "Perceptual Coding of Digital Audio",
  Proceedings of the IEEE, 2000
- C. Loeffler, A. Ligtenberg & G. Moschytz, "Practical Fast 1-D DCT
  Algorithms with 11 Multiplications", ICASSP, 1989
  (basis for fast MDCT/IMDCT and filterbank matrixing)
- K. Brandenburg, "MP3 and AAC Explained", AES 17th International
  Conference, 1999

## Books
- M. Bosi & R. Goldberg, "Introduction to Digital Audio Coding and
  Standards", Kluwer Academic Publishers, 2003

## Patent Status
All relevant Fraunhofer/Technicolor patents covering MPEG Audio Layer III
encoding and decoding expired worldwide on 23 April 2017. This
implementation is free from any patent encumbrance.

## External Tools and Third-Party Components
- LAME (LGPL-2.1) — used only externally as a quality/listening reference;
  no LAME source or library is linked into the project.
- ffmpeg/libmp3lame — used only externally as a comparison and decode tool;
  no ffmpeg or libmp3lame code is linked into the project.
- minimp3.h (CC0) — currently included by the decoder's synthesis path as
  an interim third-party component and also used for cross-validation. Its
  CC0 terms apply to that component; it is not LAME code. The project is
  not yet the final 100%-own-code release until this dependency is replaced
  by the project's independent synthesis implementation.
- `tools/mp3enc_mit_wav.cpp` and the accompanying `mp3enc-*.h` reference
  implementation are MIT-licensed validation material only. They are not
  part of the public-domain C library unless their MIT notice is preserved.

## Generated Interoperability Data
- `src/mp3/common/mpeg_layer3_huffman_tables_generated.h` is generated
  from the CC0 MPEG Annex-B tree data in `tabs_data.h` from minimp3.
  The project contains an independent Python tree traversal and output
  generator in `tools/gen_tables/gen_huffman_tables.py`; no decoder or
  encoder implementation code is copied.

No LAME, ffmpeg, or mpg123 implementation code is used by the library.
The explicitly identified minimp3 and MIT reference components retain their
own licensing and are kept separate from the original C implementation.
