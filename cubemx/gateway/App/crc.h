#ifndef APP_CRC_H
#define APP_CRC_H
#include <stddef.h>
#include <stdint.h>

uint32_t crc32_update(uint32_t crc, const void *data, size_t len); /* start with crc = 0 */
uint32_t crc32(const void *data, size_t len);
uint16_t crc16_modbus(const void *data, size_t len);

#endif
