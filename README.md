# audio-io

audio-io ist eine C++20-Bibliothek für das Lesen, Schreiben und Verarbeiten von
WAV-, MP3- und FLAC-Audiodaten. Die Implementierung enthält native Dekoder und
Encoder für MP3 und FLAC sowie portables C++-Datei-I/O.

Die Bibliothek besitzt keine externen Laufzeitabhängigkeiten für die
Audio-Codecs. WAV-, MP3- und FLAC-Funktionen sind direkt in dieser
Implementierung enthalten.

## Projektstatus

Die Version `1.0.0` bezeichnet den aktuellen Quellstand, nicht automatisch eine
umfangreich interoperabilitätsgeprüfte Veröffentlichung.

| Teil | Aktueller Stand |
|---|---|
| WAV lesen und schreiben | Implementiert |
| MP3 lesen | Native MPEG-1/2/2.5-Layer-III-Decodierung implementiert |
| MP3 schreiben | Native MPEG-1-Layer-III-CBR-Codierung implementiert |
| FLAC lesen und schreiben | Native FLAC und Ogg-FLAC implementiert |
| Metadaten | ID3v2 für MP3, RIFF INFO für WAV, Vorbis-Kommentare und PICTURE für FLAC |
| BWF-Metadaten | Struktur und WAV-Reader teilweise implementiert |
| Vollständiges Streaming | Nur unter Windows implementiert |
| Streaming für FLAC | Nicht implementiert |
| MP4/M4A/AAC | Nicht implementiert |

## Unterstützte Formate

### WAV

Lesen:

- PCM: 8-, 16-, 24- und 32-Bit
- IEEE-Float: 32-Bit und im Decoder 64-Bit
- 1 bis 8 Kanäle
- PCM-Sampleraten 8 kHz bis 192 kHz
- WAVE_FORMAT_PCM
- WAVE_FORMAT_IEEE_FLOAT
- WAVE_FORMAT_EXTENSIBLE
- Erweiterte und unbekannte PCM-Container werden nicht als Kompressionstypen unterstützt

Schreiben:

- 16-Bit PCM
- 24-Bit PCM
- 32-Bit IEEE-Float
- Anzahl Kanäle und Bitrate werden in die API-Aufrufe übernommen

Beim Schreiben mit 16 oder 24 Bit kann TPDF-Dithering verwendet werden.

### MP3

Lesen:

- MPEG-1, MPEG-2 und MPEG-2.5 Layer III
- mono und stereo
- CBR- und VBR-Dateien werden anhand ihrer MPEG-Frame-Daten erkannt
- MPEG-Frame-Scanning für Formatinformationen
- ID3v2 am Dateianfang wird übersprungen

Schreiben:

- MPEG-1 Layer III
- CBR
- mono oder stereo
- Sampleraten: 32 kHz, 44,1 kHz und 48 kHz
- Bitraten: 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256 und 320 kbit/s
- optional ID3v2.3-Tags

Der Encoder erzeugt keine XING-/Info-Seek- und Gapless-Header und verwendet
keine adaptive VBR-Auswahl. Joint-Stereo wird für stereo PCM als
Encoder-Channel-Mode-Hinweis verwendet. Der reguläre C++-API-Pfad unterstützt
keine 2-Kanal-Intensitätsspezifikation oder eine separate Auswahl des
Stereo-Modus.

Der MP3-Decoder unterstützt MPEG-2.5 und die Frame-Strukturen von MPEG-2/
MPEG-1. Interoperabilität mit einzelnen Encoder/Tag/Konfigurationen ist über
die vorhandenen Decoder- und Integrationsprüfungen zu validieren.

### FLAC

Implementierte Container:

- natives FLAC
- Ogg-FLAC

PCM-Grenzen:

- 1 bis 8 Kanäle
- 4 bis 32 Bit pro Sample
- Samplefrequenzen bis zu 1.048.575 Hz
- maximal 2^36 - 1 Sample-Frames laut Encoderprüfung
- 16 bis 65.535 Samples Blockgröße
- maximal 32 Encoder-Threads

Unterstützte FLAC-Spezialfunktionen:

- Vorbis-Kommentare
- PICTURE-Blöcke
- SEEKTABLE
- zusätzliche und undurchsichtige Metadatenblöcke
- PCM-MD5-Verifikation nach der Dekodierung
- frameweises Dekodieren über einen Callback
- natives und Ogg-FLAC-Packetisieren

Ogg-Chaining und inkrementelles Lesen komprimierter Eingabedaten sind nicht
implementiert. Die allgemeine `AudioReader`-/`AudioWriter`-API arbeitet mit
normalisierten `float`-Samples. Für verlustfreie ganzzahlige Daten steht
`FlacCodec::encodePcm()` und `FlacCodec::decodePcm()` zur Verfügung.

## Anforderungen

- C++20
- CMake 3.21 oder neuer
- Windows: MSVC
- Linux/macOS: GCC oder Clang

Unter Windows werden `WIN32`-Dateifunktionen verwendet. Ohne Windows wird auf
die C++-/std-File-I/O-Implementierung zurückgegriffen.

## Erstellen

### Windows

Das mitgelieferte Skript konfiguriert Visual Studio:

```bat
build.bat
build.bat debug
build.bat clean
```

Die Standardkonfiguration ist `Release`. Das Skript schreibt alle Buildmeldungen in eine Build-Logdatei.

Manuelle CMake-Konfiguration:

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DAUDIO_IO_BUILD_TESTS=ON ^
  -DAUDIO_IO_BUILD_TOOLS=ON
cmake --build build --config Release
```

### Linux und macOS

```sh
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DAUDIO_IO_BUILD_TESTS=ON \
  -DAUDIO_IO_BUILD_TOOLS=ON
cmake --build build
cmake --install build --prefix /usr/local
```

## CMake-Integration

Als Quellverzeichnis:

```cmake
add_subdirectory(path/to/audio-io)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE audio-io::audio-io)
```

Nach der Installation:

```cmake
find_package(audio-io CONFIG REQUIRED)
target_link_libraries(app PRIVATE audio-io::audio-io)
```

## CMake-Optionen

| Option | Standard beim Top-Level-Build | Bedeutung |
|---|---:|---|
| `AUDIO_IO_BUILD_TESTS` | `ON` | Baut Test- und Diagnoseprogramme |
| `AUDIO_IO_BUILD_TOOLS` | `ON` | Baut das Kommandozeilenwerkzeug |
| `AUDIO_IO_BUILD_EXAMPLES` | `ON` | Baut die Beispielprogramme |

Als eingebundenes Unterprojekt sind alle drei Optionen standardmäßig deaktiviert.

## Öffentliche C++-API

Die Installationsschnittstelle besteht aus den öffentlichen Headern:

- `include/audio_io/audio_format.h`
- `include/audio_io/audio_reader.h`
- `include/audio_io/audio_writer.h`
- `include/audio_io/audio_metadata.h`
- `include/audio_io/audio_stream.h`
- `include/audio_io/flac.h`
- `include/audio_io/expected.h`
- `include/audio_io/export.h`

Die Bibliothek exportiert das CMake-Ziel `audio-io::audio-io`.

### AudioReader

```cpp
audio_io::AudioReader reader;

auto data = reader.readFile("input.flac");
if (!data) {
    // data.error().message
}

auto format = reader.readFormat("input.mp3");
auto metadata = reader.readMetadata("input.wav");
```

Unterstützte Pfadtypen:

- `std::filesystem::path`
- `std::string`
- `const char*`
- unter Windows zusätzlich `std::wstring` und `const wchar_t*`

Unterstützte Dateiendungen für das Lesen:

- `.wav`, `.wave`
- `.mp3`
- `.flac`, `.oga`, `.ogg`

`ReadOptions` kann nach dem Dekodieren einen Ziel-Samplerate-Wert und einen
Zielkanalwert setzen:

```cpp
audio_io::ReadOptions options;
options.targetSampleRateHz = 48000;
options.targetChannelCount = 1;

auto data = reader.readFile("input.mp3", options);
```

Aktuelle Kanalumwandlungen:

- stereo zu mono durch arithmetisches Mitteln
- mono zu stereo durch Duplizieren
- alle anderen Kanalzahlen und Umwandlungen werden abgelehnt

Die Ratenumwandlung verwendet einen Kaiser-Fenster-Sinc-Resampler mit
64 Filtertaps. Die Ausgabe wird für jeden Kanal separat berechnet und
anschließend wieder interleaved.

### AudioWriter

```cpp
audio_io::AudioWriter writer;

auto result = writer.writeFile("output.wav", *data, 16);
if (!result) {
    // result.error().message
}
```

Ohne Qualitätsargument verwendet `writeFile()`:

- MP3: 192 kbit/s
- alle anderen unterstützten Formate: 16 Bit

Mit Qualitätsargument gilt:

- MP3: CBR-Bitrate
- WAV: 16, 24 oder 32
- FLAC: 4 bis 32 Bit

Dateierweiterungen für das Schreiben:

- `.wav`, `.wave`
- `.mp3`
- `.flac`
- `.oga`, `.ogg`

Direkte Codierfunktionen:

- `encodeMp3()`
- `encodeWav()`
- `encodeFlac()`
- `writeToFile()`

Die Float-Sample-API erwartet interleaved PCM mit normierten Werten. Nicht
endliche Samples werden von MP3 und FLAC geprüft und abgelehnt. Werte außerhalb
der Repräsentationsgrenze werden bei MP3 auf `[-1, 1]` begrenzt.

### AudioData

```cpp
struct AudioData {
    std::vector<float> samples;
    AudioFormat format;
};
```

`samples` enthält interleaved, normalisierte Float-Samples. Bei Stereo lautet
die Reihenfolge `L, R, L, R, ...`. Die Dauer eines Datenbuffers ergibt sich aus
`totalSampleFrames / sampleRateHz`.

### AudioFormat

`AudioFormat` enthält:

- `sampleRateHz`
- `channelCount`
- `sampleFormat`
- `fileFormat`
- `bitDepth`
- `bitrateKbps`
- `isVbr`
- `totalSampleFrames`
- berechnete Dauer
- Bytes pro Sample-Frame

### AudioMetadata

Die gemeinsame Struktur enthält Titel, Interpret, Album, Genre, Kommentar,
Aufnahmejahr, Tracknummer, Laufzeit, Cover-Daten und MIME-Typ sowie optional
BWF-Metadaten.

FLAC bietet zusätzlich über `audio_io::flac::FlacMetadata`:

- mehrere PICTURE-Blöcke
- zusätzliche Vorbis-Kommentare
- SEEKTABLE-Einträge
- undurchsichtige Metadatenblöcke
- Vendor-Zeichenkette

### FLAC-Spezial-API

```cpp
audio_io::flac::FlacCodec flac;

auto pcm = flac.decodePcm("input.flac");
if (!pcm) {
    // pcm.error().message
}

auto encoded = flac.encodePcm(*pcm);
auto nativeFormat = flac.readFormat("input.flac");
auto flacMetadata = flac.readMetadata("input.flac");
```

`decodePcmFrames()` dekodiert frameweise und prüft den STREAMINFO-MD5 am Ende.
Der Callback erhält nach CRC- und Wertebereichsprüfung ein Frame. Der Rückgabewert
`false` bricht die Dekodierung ab.

## Streaming

`AudioStream` stellt einen lesenden Chunk-Decoder bereit.

Aktuell:

- nur unter Windows implementiert
- WAV-Streaming
- MP3-Streaming
- kein FLAC-Streaming
- optionales Resampling beim Auslesen
- Position und Sequenzielles Seek
- MP3-Seek ist wegen MPEG-Frame-Grenzen keine direkten Dateiadressen-Zugriffe

Linux und macOS melden für Streaming einen Implementierungsfehler.

```cpp
audio_io::AudioStream stream;

audio_io::AudioStreamConfig config;
config.chunkSizeFrames = 4096;
config.bufferChunks = 3;
config.targetSampleRateHz = 48000;

auto opened = stream.open("input.wav", config);
if (!opened) {
    // opened.error().message
}

while (!stream.isEndOfStream()) {
    auto chunk = stream.readChunk();
    if (!chunk) {
        break;
    }
    if (!chunk->empty()) {
        // chunk->size() float-Samples
    }
}
```

Die Schreibseite `AudioWriteStream` ist ebenfalls nur unter Windows
implementiert. Sie unterstützt WAV- und MP3-Ausgabe, sammelt MP3-Payload bis
zum Schließen und patcht anschließend die WAV-RIFF-Größen.

## Beispiele

### Formatkonvertierung über die API

```cpp
#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>

int main() {
    audio_io::AudioReader reader;
    audio_io::AudioWriter writer;

    auto input = reader.readFile("input.mp3");
    if (!input) return 1;

    auto output = writer.writeFile("output.flac", *input, 24);
    return output && *output ? 0 : 1;
}
```

Quelle und Zielformat werden jeweils aus der Dateiendung bestimmt. Damit sind
Konvertierungen zwischen den unterstützten Formaten möglich: WAV, MP3, natives
FLAC und Ogg-FLAC. Die Audiodaten werden dekodiert und neu codiert; MP3-Ausgabe
ist verlustbehaftet. Gemeinsame Metadaten können beim Einsatz des CLI-Konverters
übernommen werden.

### Resampling beim Lesen

```cpp
#include <audio_io/audio_reader.h>

int main() {
    audio_io::AudioReader reader;

    audio_io::ReadOptions options;
    options.targetSampleRateHz = 48000;
    options.targetChannelCount = 2;

    auto input = reader.readFile("input.wav", options);
    return input ? 0 : 1;
}
```

## Kommandozeilen-Konverter

`audio-io-cli` liest das Quellformat und wählt das Zielformat anhand der
Ausgabe-Endung:

```text
audio-io-cli convert <input> <output> [--quality <value>] [--overwrite]
audio-io-cli --help
```

Unterstützte Ein- und Ausgabe-Endungen sind `.wav`, `.wave`, `.mp3`, `.flac`,
`.oga` und `.ogg`. `.flac` wählt den nativen FLAC-Container; `.oga` und `.ogg`
wählen Ogg-FLAC. So kann jede unterstützte Quelle in jedes unterstützte
Zielformat konvertiert werden.

`--quality` bedeutet je nach Ziel:

- MP3: CBR-Bitrate in kbit/s
- WAV: 16- oder 24-Bit PCM, oder 32-Bit IEEE-Float
- FLAC/Ogg-FLAC: Integer-Bittiefe von 4 bis 32 Bit

Ohne `--quality` gelten die `AudioWriter::writeFile()`-Standardwerte:
192 kbit/s für MP3 und 16 Bit für WAV/FLAC. Bestehende Ausgabedateien werden
nicht überschrieben, außer `--overwrite` ist angegeben. Gemeinsame Metadaten
werden gelesen und an den Writer übergeben; formatabhängige Metadaten, die das
Zielformat nicht unterstützt, können einen Schreibfehler verursachen.

## Projektstruktur

```text
include/audio_io/
├── audio_format.h
├── audio_reader.h
├── audio_writer.h
├── audio_metadata.h
├── audio_stream.h
├── flac.h
├── expected.h
└── export.h

src/
├── audio_reader.cpp
├── audio_writer.cpp
├── audio_stream.cpp
├── io/
├── resampler/
├── metadata/
├── wave/
├── flac/
└── mp3/

tests/
├── wave/
│   └── test_wav_codec.cpp
├── mp3/
│   ├── test_encoder.cpp
│   ├── test_encoder_roundtrip.cpp
│   └── test_planar_conversion.cpp
├── flac/
│   ├── test_flac_codec.cpp
│   └── test_flac_integration.cpp
└── integration/
    ├── test_public_api.cpp
    └── test_streaming.cpp

tools/
├── audio_converter.cpp
├── codec_benchmark.cpp
├── resampler_inspector.cpp
├── mp3_decoder_probe.cpp
└── mp3_decoder_probe_wav.cpp

examples/
├── read_audio_file.cpp
└── stream_and_resample.cpp

build.bat
CMakeLists.txt
LICENSE
README.md
```

## Fehlerbehandlung

Operationen geben `Expected<T, AudioError>` oder `FlacCodec`-
`Expected<T, FlacError>` zurück.

```cpp
auto result = reader.readFile("audio.mp3");
if (!result) {
    std::cerr << result.error().message << '\n';
    std::cerr << "Systemfehlercode: "
              << result.error().systemErrorCode << '\n';
}
```

`systemErrorCode` enthält unter Windows einen Win32-/Dateisystemfehlercode.
Auf anderen Plattformen oder für formatbezogene Fehler ist der Wert typischerweise
`0`.

## Tests

Die CMake-Testkonfiguration enthält Audio-, MP3-, FLAC-, Streaming-, Resampler-
und Integrationsprogramme.

```sh
ctest --test-dir build --output-on-failure
```

Unter einem Multi-Config-Generator wie Visual Studio muss die Konfiguration
angegeben werden:

```bat
ctest --test-dir build -C Release --output-on-failure
```

Die Tests validieren Implementierungseigenschaften, sind aber keine Garantie für
vollständige MPEG- oder FLAC-Interoperabilität mit allen vorhandenen
Encoder-, Container- und Tag-Kombinationen.

Der optionale Corpus-Integrationstest verwendet alle unterstützten Audiodateien
im Verzeichnisbaum aus `AUDIO_IO_CORPUS_DIR`. Ist die Variable nicht gesetzt,
überspringt er diesen zusätzlichen Test. Ist sie gesetzt, muss sie auf ein
Verzeichnis mit mindestens einer unterstützten Audiodatei zeigen; nicht
dekodierbare Dateien lassen den Test fehlschlagen. Die übrigen Tests verwenden
synthetische Daten und benötigen keinen externen Corpus. Der Pfad kann lokal
oder in der CI-Umgebung gesetzt werden und gehört nicht in eine versionierte
Projektkonfiguration. Bei Ausführung über CTest werden relative Pfade relativ
zum Repository-Root aufgelöst.

## Installation und Pakete

Eine lokale Installation enthält die öffentliche SDK-Struktur:

```text
install/
├── bin/
│   └── audio-io.dll
├── lib/
│   ├── audio-io.lib
│   └── cmake/audio-io/
└── include/audio_io/
```

Auf Windows ist `audio-io.dll` die Laufzeitbibliothek und `audio-io.lib` die
Importbibliothek für den Linker. Beide Dateien werden zusammen benötigt.
Unter Linux oder macOS werden die entsprechenden Laufzeit- und
Archivdateien in `lib/` installiert.

Das Windows-Buildskript erstellt zusätzlich unter `package/` ein ZIP-Paket.
Es enthält Laufzeitbibliothek, CLI-Konverter, Importbibliothek, öffentliche
Header, CMake-Pakete und Dokumentation. Der CLI-Konverter wird in `bin/`
neben der DLL installiert. Diagnosewerkzeuge, Tests und Lernbeispiele werden
nicht in das SDK-Paket aufgenommen.

## Lizenz

Dieses Projekt wird unter der
[PolyForm Noncommercial License 1.0.0](LICENSE) veröffentlicht.

Erlaubt sind unter anderem private Nutzung, Hobby-Anwendungen, Bildung,
Forschung und andere nicht kommerzielle Zwecke. Kommerzielle Nutzung ist unter
dieser Lizenz nicht erlaubt. Für kommerzielle Nutzung ist eine separate Lizenz
des Rechteinhabers erforderlich.
