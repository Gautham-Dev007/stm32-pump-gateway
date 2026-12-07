#include "cmd_modbus.h"

#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "modbus.h"
#include "modbus_hal.h"

static int num(const char *s, long lo, long hi, long *out)
{
    char *end;
    long v = strtol(s, &end, 0);
    if (*s == '\0' || *end != '\0' || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

int cmd_modbus(int argc, char **argv)
{
    if (argc == 1) {
        modbus_hal_print_status();
        return 0;
    }

    long fc, st, start, v[123];
    if (argc < 5 || num(argv[1], 1, 16, &fc) || num(argv[2], 0, 247, &st) || num(argv[3], 0, 65535, &start)) {
        return -1;
    }
    uint8_t req[MB_MAX_ADU];
    size_t n = 0;
    int nv = argc - 4;
    if (fc == 15) {
        /* coils as one bit string, first coil first: modbus 15 1 8 1011001110 */
        size_t len = strlen(argv[4]);
        if (nv != 1 || len < 1u || len > 200u || strspn(argv[4], "01") != len) return -1;
        uint8_t b[25] = { 0 };
        for (size_t i = 0; i < len; i++) if (argv[4][i] == '1') b[i / 8u] |= (uint8_t)(1u << (i % 8u));
        n = mb_build_write_coils(req, (uint8_t)st, (uint16_t)start, (uint16_t)len, b);
        nv = 0;
    }
    for (int i = 0; i < nv && i < 123; i++) {
        if (num(argv[4 + i], 0, 65535, &v[i])) return -1;
    }
    if (fc >= 1 && fc <= 4 && nv == 1) {
        n = mb_build_read(req, (uint8_t)st, (uint8_t)fc, (uint16_t)start, (uint16_t)v[0]);
    } else if ((fc == 5 || fc == 6) && nv == 1) {
        n = mb_build_write_single(req, (uint8_t)st, (uint8_t)fc, (uint16_t)start, (uint16_t)v[0]);
    } else if (fc == 16) {
        uint16_t r[123];
        for (int i = 0; i < nv; i++) r[i] = (uint16_t)v[i];
        n = mb_build_write_regs(req, (uint8_t)st, (uint16_t)start, (uint16_t)nv, r);
    }
    if (n == 0) {
        cli_printf("error: bad request (check function code, address and quantity limits)\r\n");
        return 1;
    }
    int r = modbus_hal_request(req, (uint16_t)n);
    if (r == MB_E_ARG) {
        cli_printf("error: set 'config set modbus.role 1' (master) and reboot first\r\n");
        return 1;
    }
    if (r != 0) {
        cli_printf("error: %s\r\n", mb_result_str(r));
        return 1;
    }
    cli_printf("sent; the answer is logged\r\n");
    return 0;
}
