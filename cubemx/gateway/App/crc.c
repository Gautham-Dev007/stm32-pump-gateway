#include "crc.h"

/* Bitwise implementations: small flash footprint; speed is irrelevant for a few hundred bytes. */
uint32_t crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

uint32_t crc32(const void *data, size_t len)
{
    return crc32_update(0, data, len);
}

uint16_t crc16_modbus(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint16_t crc = 0xFFFF;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (uint16_t)((crc >> 1) ^ (0xA001u & (0u - (crc & 1u))));
    }
    return crc;
}
