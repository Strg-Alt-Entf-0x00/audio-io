# Glossar — MPEG Audio Layer III

Jede Abkürzung und jeder Fachbegriff, der im Projekt vorkommt,
einmal in einfachem Deutsch/Englisch erklärt.

---

## A

**ABR** (Average Bit Rate)  
Bitratenmodus, bei dem der Encoder über das gesamte Stück eine
Ziel-Bitrate einhält, einzelne Frames aber mehr oder weniger Bits
bekommen dürfen.

**ATH** (Absolute Threshold of Hearing)  
Die frequenzabhängige Hörschwelle des Menschen (in Stille).
Töne unterhalb dieser Schwelle sind unhörbar — der Encoder kann
dort beliebig viel Rauschen einführen, ohne dass es wahrgenommen wird.

**Alias-Reduction**  
Ein Satz von 8 Butterfly-Operationen an den Grenzen der 32 Subbänder,
der das Aliasing der Polyphasen-Filterbank rückgängig macht.
Nur bei Long-Blöcken angewendet.

---

## B

**big_values**  
Die Anzahl der Paare (x, y) im "big_values"-Bereich des Huffman-
kodierten Datenstroms, d. h. Werte, die betragsmäßig > 1 sein können.

**Bit Reservoir**  
Ein Mechanismus, der es erlaubt, ungenutzte Bits eines Frames in den
nächsten zu "übertragen". Maximale Größe: 511 Byte.
Häufigste Fehlerquelle bei naiven Decoder-Implementierungen.

**Block Type**  
Steuert, welches MDCT-Fenster und wie viele MDCT-Punkte verwendet werden.
- `0` = long (36 Punkte)
- `1` = start (Übergang long→short)
- `2` = short (3 × 12 Punkte)
- `3` = stop  (Übergang short→long)

---

## C

**CBR** (Constant Bit Rate)  
Jeder Frame hat exakt dieselbe Anzahl Bytes.

**count1-Region**  
Der hintere Teil des Huffman-kodierten Bereichs, in dem Koeffizient-
Quadrupel (v, w, x, y) mit Werten aus {0, ±1} kodiert werden
(Tabellen 32 und 33).

---

## F

**FFT** (Fast Fourier Transform)  
Schnelle Implementierung der Diskreten Fourier-Transformation.
Im psychoakustischen Modell: 1024-Punkt-FFT auf dem Original-PCM
(Hann-gefenstert), um das Frequenzspektrum zu analysieren.

**Filterbank**  
Teilt das Audiosignal in 32 Frequenzbänder (Subbänder) auf
(Analyse) oder setzt sie wieder zusammen (Synthese).
Implementierung: 32-Band-Polyphasen-FIR mit 512-Tap-Prototypfilter.

**Free Format**  
Bitrate-Index 0: die tatsächliche Bitrate ist nicht im Header
codiert, sondern muss aus der Frame-Größe erschlossen werden.
Von vielen Decodern nicht unterstützt.

---

## G

**global_gain**  
Ein 8-Bit-Wert im Side-Information-Header (0–255), der den globalen
Quantisierungsschritt für ein Granule steuert.
Größerer Wert → gröbere Quantisierung → mehr Rauschen, weniger Bits.

**Granule**  
Grundlegende zeitliche Einheit des Encoders.
MPEG-1: 2 Granules à 576 Samples pro Frame = 1152 Samples/Frame.
MPEG-2/2.5: 1 Granule à 576 Samples/Frame.

---

## H

**Huffman-Kodierung**  
Verlustfreie Entropiekodierung. MP3 verwendet 32 verschiedene
Tabellen für big_values und 2 Tabellen (32, 33) für count1-Quadrupel.

---

## I

**IMDCT** (Inverse Modified Discrete Cosine Transform)  
Wandelt 18 Frequenzlinien in 36 Zeit-Samples um (Long-Block) oder
6 Frequenzlinien in 12 Zeit-Samples (Short-Block).
Implementiert über Loeffler/Lee-Butterflies, nicht Brute-Force.

**Intensity Stereo**  
Stereo-Kodierungsmethode für hochfrequente Scalefactor-Bänder:
Nur der linke Kanal wird vollständig kodiert; der rechte wird durch
eine Skalierung (is_ratio) daraus abgeleitet.

---

## J

**Joint Stereo**  
Oberbegriff für MS-Stereo und/oder Intensity-Stereo.
Wird granularfein ein- und ausgeschaltet.

---

## L

**linbits**  
Bei Huffman-Tabellen 16–31: zusätzliche Bits für Werte ≥ 15
(ESC-Code). Ermöglicht die Kodierung beliebig großer Werte.

**Long Block**  
Ein MDCT-Block mit 36-Punkt-MDCT (= 18 Subband-Samples als Input).
Gut für stationäre Signale.

**LTO** (Link-Time Optimization)  
Compiler-Technik, bei der der Optimizer über Datei- und
Übersetzungseinheitsgrenzen hinweg optimiert. Macht die Aufteilung
in viele kleine Dateien performance-neutral.

---

## M

**MDCT** (Modified Discrete Cosine Transform)  
Kernalgorithmus des MP3-Encoders. Wandelt Subband-Samples in
Frequenzlinien um. Die "Modifikation" (Überlappung um 50 %) erlaubt
perfekte Rekonstruktion mit Overlap-Add.

**Mixed Block**  
Blocktyp, der die ersten 2 Subbänder als Long-Block und die
restlichen 30 Subbänder als Short-Block behandelt.

**MS-Stereo** (Mid/Side Stereo)  
Stereo-Kodierungsmethode: anstatt L und R zu senden, werden
M = (L+R)/√2 und S = (L-R)/√2 kodiert.
Spart Bits, wenn L ≈ R (z. B. zentrierte Instrumente).

---

## N

**NMR** (Noise-to-Mask Ratio)  
Verhältnis von Quantisierungsrauschen zu Maskierungsschwelle.
NMR < 0 dB = Rauschen unhörbar = gute Qualität.

---

## P

**Part2_3_length**  
Anzahl der Bits, die für Scalefactoren + Huffman-Daten eines
Granule/Kanals verwendet werden.

**Perceptual Entropy (PE)**  
Maß für die Informationsmenge in einem Granule, gewichtet nach
dem psychoakustischen Modell. Wird im Transient-Detektor verwendet.

**Pre-Echo**  
Hörbares Rauschen *vor* einem transienten Ereignis (Attack), das
entsteht, wenn ein Long-Block einen Transient enthält.
Vermieden durch rechtzeitigen Wechsel auf Short-Blocks.

**Preflag**  
Ein Bit im Side-Info: wenn gesetzt, werden für die oberen
Scalefactor-Bänder zusätzliche Quantisierungsschritte (pretab[sfb])
addiert — spart Bits bei hochfrequenten Signalen.

---

## R

**Requantisierung**  
Decoder-Schritt: wandelt quantisierte Integer-Koeffizienten ix[]
in Gleitkomma-Frequenzlinien xr[] um.
Formel: xr = sign(ix) · |ix|^(4/3) · 2^(gain-Terme)

**rzero-Region**  
Der hintere Teil von ix[576], der nur Nullen enthält (keine Bits
im Datenstrom — implizit 0).

---

## S

**scfsi** (Scalefactor Select Information)  
4 Bits pro Kanal (MPEG-1 only): wenn gesetzt, übernimmt Granule 1
die Scalefactoren von Granule 0 für das entsprechende Band.
Spart Bits bei stationären Signalen.

**Scalefactor** (sf)  
Ein pro-Scalefactor-Band gespeicherter Wert, der den lokalen
Quantisierungsschritt feinjustiert.

**Scalefactor Band** (sfb)  
Eine Gruppe von zusammenhängenden MDCT-Frequenzlinien, die denselben
Scalefactor teilen. Entspricht in etwa einem Bark-Band.

**SFB** → siehe Scalefactor Band

**Short Block**  
Drei 12-Punkt-MDCTs pro Granule. Besser für transiente Signale
als Long Blocks (feinere Zeitauflösung, gröbere Frequenzauflösung).

**SIMD** (Single Instruction Multiple Data)  
Prozessortechnik, die dieselbe Operation auf mehrere Datenwerte
gleichzeitig anwendet. Im Projekt: SSE2 (4 floats) und AVX2+FMA
(8 floats + fusioniertes Multiply-Add).

**Side Information**  
Metadaten-Teil des Frames (17 oder 32 Byte), der alle Parameter
für die Dequantisierung enthält (global_gain, scalefac_compress, etc.)

**Spreading Function**  
Modelliert, wie ein Ton die Wahrnehmung benachbarter Frequenzen
beeinflusst (simultane Maskierung). Im Bark-Raum modelliert.

---

## T

**Temporal Masking**  
Ein lauter Ton verdeckt leise Töne nicht nur gleichzeitig, sondern
auch kurz *davor* (Vor-Verdeckung, ~5 ms) und *danach*
(Nach-Verdeckung, ~100 ms).

---

## V

**VBR** (Variable Bit Rate)  
Die Bitrate variiert von Frame zu Frame, gesteuert durch die
psychoakustische Qualitätsvorgabe (vbr_quality 0–9).

---

## X

**xmin[sfb]**  
Die maximal erlaubte Quantisierungsverzerrung pro Scalefactor-Band,
berechnet vom psychoakustischen Modell.
xmin = masking_threshold[sfb] / SMR

**Xing/Info-Header**  
Optionaler Header im ersten MP3-Frame (kein ID3-Tag), der die
Frame-Anzahl, Byte-Anzahl und eine Seek-Tabelle enthält.
Ermöglicht korrekte Dauer- und Seek-Anzeige in Playern.
