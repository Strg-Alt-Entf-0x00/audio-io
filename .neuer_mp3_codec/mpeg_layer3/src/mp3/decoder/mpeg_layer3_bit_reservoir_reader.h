// ============================================================
// Datei:    mpeg_layer3_bit_reservoir_reader.h
// Zweck:    Verwaltet den Bit-Reservoir-Ringpuffer (max. 511 Bytes).
//           main_data kommt nicht immer aus dem aktuellen Frame —
//           der Decoder muss Bytes aus früheren Frames im Ringpuffer
//           gehalten haben und ein Lesefenster darin anlegen.
//           Häufigste Fehlerquelle bei naiven Implementierungen.
// Davor:    mpeg_layer3_side_info_parser.h
// Danach:   mpeg_layer3_scalefactor_decoder.h
// ============================================================

#ifndef MPEG_LAYER3_BIT_RESERVOIR_READER_H
#define MPEG_LAYER3_BIT_RESERVOIR_READER_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../../../include/mpeg_layer3.h"
#include "../common/mpeg_layer3_bit_reader.h"

/* Forward-declare the decoder struct so we can use it here.
 * The full definition is in mpeg_layer3_decoder.h which includes us,
 * so we use a forward reference. */
struct mpeg_layer3_decoder;

/*
 * Add main_data bytes from the current frame into the reservoir and
 * set up a bit reader window starting `main_data_begin` bytes back.
 *
 * Parameters:
 *   dec            — decoder state (holds reservoir ring buffer)
 *   frame_data     — pointer to the start of the current frame
 *   frame_len      — total available bytes
 *   header_offset  — byte offset of the sync word in frame_data
 *   gr             — granule index (0 or 1)
 *   out_reader     — [out] initialised bit reader for main_data
 */
static inline void mpeg_layer3_bit_reservoir_fill(
    struct mpeg_layer3_decoder *dec,
    const uint8_t              *frame_data,
    size_t                      frame_len,
    size_t                      header_offset,
    int                         gr,
    mpeg_layer3_bit_reader     *out_reader)
{
    /* Compute where main_data starts in the current frame:
     *   header(4) + optional CRC(2) + side_info(N) */
    size_t main_data_start = header_offset + 4
        + (size_t)(dec->header.crc_protected ? 2 : 0)
        + (size_t)dec->header.side_info_size;

    size_t frame_end = header_offset + (size_t)dec->header.frame_size;
    if (frame_end > frame_len) frame_end = frame_len;

    size_t main_data_len = (frame_end > main_data_start)
        ? frame_end - main_data_start : 0;

    /* --- Append current frame's main_data bytes to the reservoir --- */
    for (size_t i = 0; i < main_data_len; ++i) {
        dec->reservoir[dec->reservoir_head] = frame_data[main_data_start + i];
        dec->reservoir_head = (dec->reservoir_head + 1) % MPEG_LAYER3_RESERVOIR_SIZE;
        if (dec->reservoir_bytes < MPEG_LAYER3_RESERVOIR_SIZE)
            ++dec->reservoir_bytes;
    }

    /* The reader starts main_data_begin bytes before the current frame's
     * main_data, then continues through the current frame.  Copy that
     * logical range into a linear window so ring wrap is invisible to the
     * bit reader. */
    (void)gr;
    int back = dec->side_info.main_data_begin;
    int history = dec->reservoir_bytes - (int)main_data_len;
    if (history < 0) history = 0;
    if (back > history) back = history;

    int current_start = dec->reservoir_head - (int)main_data_len;
    while (current_start < 0) current_start += MPEG_LAYER3_RESERVOIR_SIZE;
    current_start %= MPEG_LAYER3_RESERVOIR_SIZE;

    int read_pos = current_start - back;
    while (read_pos < 0) read_pos += MPEG_LAYER3_RESERVOIR_SIZE;
    read_pos %= MPEG_LAYER3_RESERVOIR_SIZE;

    size_t window_len = (size_t)back + main_data_len;
    for (size_t i = 0; i < window_len; ++i)
        dec->main_data_window[i] =
            dec->reservoir[(read_pos + (int)i) % MPEG_LAYER3_RESERVOIR_SIZE];

    mpeg_layer3_bit_reader_init(out_reader, dec->main_data_window, window_len);
}

#endif /* MPEG_LAYER3_BIT_RESERVOIR_READER_H */
