# MPEG Audio Layer III — Architektur-Übersicht

*Big Picture zuerst: komplette Signalkette in Klartext, vor jedem Code.*

---

## 1. Was ein MP3-Frame ist

Ein MP3-Datenstrom besteht aus aufeinanderfolgenden **Frames**.  
Jeder Frame enthält:

- **4 Byte Header** (Sync-Word + Version + Bitrate + Samplerate + Kanalmode …)
- **Optional 2 Byte CRC**
- **Side Information** (17 oder 32 Byte): Metadaten für die Quantisierung
- **Main Data**: die eigentlichen Audio-Bits (Scalefactoren + Huffman-Daten)

Main Data kann sich über Frame-Grenzen hinweg erstrecken (→ **Bit Reservoir**).

---

## 2. Decoder-Pipeline (Bit-Stream → PCM)

```
[MP3-Bytes]
     │
     ▼
┌─────────────────────────────┐
│  1. Sync & Header-Parse     │  12-Bit-Sync finden, Header-Felder lesen
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  2. CRC-Prüfung (optional)  │
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  3. Side-Info-Parse         │  main_data_begin, scfsi, granule-Parameter
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  4. Bit-Reservoir-Handling  │  Fenster in 511-Byte-Ringpuffer legen
└────────────┬────────────────┘
             │
         [pro Granule/Kanal]
             │
             ▼
┌─────────────────────────────┐
│  5. Scalefactor-Decode      │  scfsi-Übernahme, slen1/slen2
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  6. Huffman-Decode          │  big_values (3 Regionen) + count1 (Quadrupel)
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  7. Requantisierung         │  ix[i]^(4/3) · 2^(gain-Terme) → xr[576]
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  8. Short-Block-Reorder     │  nur bei block_type=2 (short/mixed)
└────────────┬────────────────┘
             │
         [beide Kanäle zusammen]
             │
             ▼
┌─────────────────────────────┐
│  9. Stereo-Rekonstruktion   │  MS: L=(M+S)/√2, R=(M-S)/√2
│                             │  Intensity: obere sfb aus linkem Kanal
└────────────┬────────────────┘
             │
         [pro Kanal]
             │
             ▼
┌─────────────────────────────┐
│ 10. Alias-Reduction         │  8 Butterfly-Koeffizientenpaare cs/ca
│     (nur Long-Blöcke)       │  an je 17 Subband-Grenzen
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│ 11. IMDCT + Overlap-Add     │  36-Punkt (long) oder 3×12-Punkt (short)
│                             │  Loeffler/Lee-Butterflies, nicht Brute-Force
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│ 12. Frequenz-Inversion      │  ungerade Subbänder: jedes 2. Sample negieren
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│ 13. Polyphasen-Synthese-    │  32-Band-FIR, 512-Tap-Prototypfilter
│     Filterbank              │  schnelle Matrixierung via Loeffler-DCT
└────────────┬────────────────┘
             │
             ▼
         [PCM float32/int16]
```

---

## 3. Encoder-Pipeline (PCM → Bit-Stream)

```
[PCM float32/int16]
     │
     ▼
┌─────────────────────────────┐
│  1. Polyphasen-Analyse-     │  32-Band-FIR (Spiegel der Synthese-FB)
│     Filterbank              │  → 32 Subband-Samples/Zeitschritt
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  2. Transient-Erkennung     │  Energieverhältnis kurzer Sub-Fenster
│                             │  → Block-Typ (long/start/short/stop)
│                             │  *** größter Qualitäts-Hebel ***
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  3. Psychoakustisches       │  1024-Pt FFT + Tonalitätsklassifikation
│     Modell (Klasse II)      │  + Spreading + ATH + Verdeckung
│                             │  → xmin[sfb] (Maskierungsschwellen)
└────────────┬────────────────┘
             │
         [beide Kanäle zusammen]
             │
             ▼
┌─────────────────────────────┐
│  4. Stereo-Modus-Entsch.    │  LR / MS / Intensity, granularfein
└────────────┬────────────────┘
             │
         [pro Kanal]
             │
             ▼
┌─────────────────────────────┐
│  5. Vorwärts-MDCT           │  long/short/mixed + Alias-Reduction-BF
│                             │  → 576 Frequenzlinien
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  6. Quantisierungs-         │  Innere Schleife: Noise-Shaping per sfb
│     Doppelschleife          │  Äußere Schleife: Rate-Control (Bisektion)
│                             │  → ix[576] + Scalefactoren
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  7. Huffman-Regionsgrenzen- │  region0/1_count optimieren (DP-Suche)
│     Optimierung + Encode    │  → Bit-Strings
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  8. Bit-Reservoir-          │  main_data_begin berechnen,
│     Buchhaltung             │  511-Byte-Grenze respektieren
└────────────┬────────────────┘
             │
             ▼
┌─────────────────────────────┐
│  9. Bitstream-Packing       │  Header + CRC + Side-Info + Main-Data
│                             │  → fertige Frame-Bytes
└────────────┬────────────────┘
             │
             ▼
         [MP3-Bytes]
```

---

## 4. Bit-Reservoir — die häufigste Fehlerquelle

Das Bit-Reservoir erlaubt es einem Frame, Bits aus zukünftigen Frames
"vorzuziehen" oder in späteren Frames zu speichern.  
`main_data_begin` gibt an, wie viele Bytes *vor* dem aktuellen Frame
im Ringpuffer stehen, die zu den Main-Data dieses Frames gehören.

**Wichtig:** Der Ring-Puffer ist maximal 511 Bytes groß.  
Naive Implementierungen, die einfach den aktuellen Frame lesen,
produzieren bei nahezu jedem realen MP3 falsche Ausgabe.

---

## 5. SIMD-Strategie

Drei Codepfade, Auswahl beim ersten `encoder_create`/`decoder_create`
via CPUID-Dispatch (Funktionszeiger-Tabelle):

| Pfad          | Voraussetzung      | Hotspots                          |
|---------------|--------------------|-----------------------------------|
| Scalar        | immer              | Referenz, korrekt, langsam        |
| SSE2          | alle x86-64-CPUs   | 4× float parallel                 |
| AVX2+FMA      | Haswell+ (~2013+)  | 8× float + fusioniertes MAC       |

Dateiaufteilung (viele kleine, klar benannte Dateien) hat mit aktivem
**LTO/IPO** exakt null Einfluss auf den Maschinencode.

---

## 6. Umsetzungsreihenfolge (Meilensteine)

1. `common/` — Bit-IO, Tabellen, Fenster (testbar, Fundament)
2. **Decoder komplett** — kleinerer Suchraum, kein Rate-Distortion
3. Encoder: Filterbank + MDCT (ohne Psy-Modell) → gültige, schlechte Streams
4. Encoder: Quantisierung + echtes Psy-Modell + Block-Switching
5. VBR/ABR, Stereo-Modus-Entscheidung, scfsi
6. SIMD-Pfade (erst nach korrekter Scalar-Referenz)
7. Multithreading-Pipeline
8. MPEG-2/2.5-Samplerate-Support

## 7. Forensischer Encoder-Trace

Für reproduzierbare Frame-Diagnosen kann der Encoder optional eine CSV-Datei
schreiben. Der normale Codec-Lauf bleibt unverändert, wenn die Variable nicht
gesetzt ist:

```powershell
$env:MPEG_LAYER3_TRACE = "D:\trace\encoder.csv"
.\build\tests\Release\test_wav_corpus.exe input.wav output.mp3
Remove-Item Env:MPEG_LAYER3_TRACE
python tools\trace_summary.py D:\trace\encoder.csv
```

Der Trace enthält pro Frame, Granule und Kanal unter anderem global_gain,
part2_3_length, big_values, Huffman-Tabellen, MDCT-/Quantizer-Energie,
Quantizer-Bereich, die Energie aller 21 Long-Scalefactor-Bänder sowie
hochaufgelöste Zeiten für Analyse, Quantisierung und Bitstream-Packing.

---

*Für Fachbegriff-Erklärungen: siehe [`docs/mp3/glossary.md`](glossary.md)*
