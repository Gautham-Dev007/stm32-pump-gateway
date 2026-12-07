#include "check.h"
#include "crc.h"
#include <string.h>

int main(void)
{
    const char *v = "123456789";                      /* standard check string */
    CHECK(crc32(v, 9) == 0xCBF43926u);                /* CRC-32/ISO-HDLC check value */
    CHECK(crc16_modbus(v, 9) == 0x4B37);              /* CRC-16/MODBUS check value */
    CHECK(crc32_update(crc32_update(0, v, 4), v + 4, 5) == 0xCBF43926u);  /* incremental */
    /* Modbus spec example frame: 01 03 00 00 00 0A -> CRC C5 CD (sent low byte first) */
    const unsigned char f[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A};
    CHECK(crc16_modbus(f, sizeof f) == 0xCDC5);
    CHECK(crc32("", 0) == 0);
    return CHECK_DONE();
}
