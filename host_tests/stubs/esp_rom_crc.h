#pragma once
#include <stdint.h>
/* Host shim matching esp_rom_crc32_le(0, buf, len) semantics
 * (reflected IEEE CRC32, init/final XOR 0xFFFFFFFF). */
static inline uint32_t esp_rom_crc32_le(uint32_t crc,
                                        const uint8_t *buf, uint32_t len)
{
    crc ^= 0xFFFFFFFFU;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)-(int32_t)(crc & 1U));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}
