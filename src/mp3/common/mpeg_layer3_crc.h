#ifndef MPEG_LAYER3_CRC_H
#define MPEG_LAYER3_CRC_H

#include <stddef.h>
#include <stdint.h>

static inline uint16_t mpeg_layer3_crc16(
    const uint8_t *data, size_t length, uint16_t initial_value)
{
    uint16_t crc = initial_value;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)(data[i] << 8);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000u)
                ? (uint16_t)((crc << 1) ^ 0x8005u)
                : (uint16_t)(crc << 1);
    }
    return crc;
}

#endif
