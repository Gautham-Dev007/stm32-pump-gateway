#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "modbus.h"

/* ---- a small data model holding the spec example values ---- */
static uint8_t coils[4096], discrete[4096];
static uint16_t holding[4096], input[4096];
static int fail_addr = -1;   /* address that makes the model fail (slave failure) */
static int lax_model;        /* the model does no range check of its own (the library must) */

static int rd_bits(void *c, mb_table_t t, uint16_t a, uint16_t n, uint8_t *bits)
{
    (void)c;
    if (lax_model) return 0;
    if ((unsigned)a + n > 4096u) return MB_EX_ILLEGAL_ADDRESS;
    const uint8_t *src = t == MB_TBL_COILS ? coils : discrete;
    /* sloppy on purpose: fills whole bytes, also the bits beyond n (the library must clear them) */
    for (uint16_t i = 0; i < ((n + 7u) / 8u) * 8u && a + i < 4096; i++) if (src[a + i]) bits[i / 8] |= (uint8_t)(1u << (i % 8));
    return 0;
}
static int rd_regs(void *c, mb_table_t t, uint16_t a, uint16_t n, uint16_t *v)
{
    (void)c;
    if (lax_model) { memset(v, 0, n * sizeof *v); return 0; }
    if ((unsigned)a + n > 4096u) return MB_EX_ILLEGAL_ADDRESS;
    if (fail_addr >= 0 && (unsigned)fail_addr >= a && (unsigned)fail_addr < (unsigned)a + n) return MB_EX_SLAVE_FAILURE;
    memcpy(v, (t == MB_TBL_HOLDING ? holding : input) + a, n * sizeof *v);
    return 0;
}
static int wr_bits(void *c, uint16_t a, uint16_t n, const uint8_t *bits)
{
    (void)c;
    if ((unsigned)a + n > 4096u) return MB_EX_ILLEGAL_ADDRESS;
    for (uint16_t i = 0; i < n; i++) coils[a + i] = (bits[i / 8] >> (i % 8)) & 1u;
    return 0;
}
static int wr_regs(void *c, uint16_t a, uint16_t n, const uint16_t *v)
{
    (void)c;
    if ((unsigned)a + n > 4096u) return MB_EX_ILLEGAL_ADDRESS;
    memcpy(holding + a, v, n * sizeof *v);
    return 0;
}
static const mb_map_t map = { rd_bits, rd_regs, wr_bits, wr_regs };
static mb_slave_t slave = { .addr = 0x11, .map = &map };

static void bytes(uint8_t *dst, size_t *len, const char *hex)
{
    size_t n = 0;
    for (const char *p = hex; *p;) {
        if (*p == ' ') { p++; continue; }
        unsigned v;
        sscanf(p, "%2x", &v);
        dst[n++] = (uint8_t)v;
        p += 2;
    }
    *len = n;
}

/* Sends a hex request to the slave; checks the response bytes (or no response when expect == NULL). */
static int exchange(const char *req_hex, const char *rsp_hex)
{
    uint8_t req[300], rsp[300], want[300];
    size_t rl, wl, n;
    bytes(req, &rl, req_hex);
    n = mb_slave_process(&slave, req, rl, rsp);
    if (!rsp_hex) return n == 0;
    bytes(want, &wl, rsp_hex);
    return n == wl && memcmp(rsp, want, n) == 0;
}

static void set_bits(uint8_t *tbl, unsigned start, const uint8_t *packed, unsigned n)
{
    for (unsigned i = 0; i < n; i++) tbl[start + i] = (packed[i / 8] >> (i % 8)) & 1u;
}

static void spec_examples(void)
{
    memset(coils, 0, sizeof coils);
    memset(discrete, 0, sizeof discrete);
    memset(holding, 0, sizeof holding);
    memset(input, 0, sizeof input);
    set_bits(coils, 19, (const uint8_t[]){ 0xCD, 0x6B, 0xB2, 0x0E, 0x1B }, 37);
    set_bits(discrete, 196, (const uint8_t[]){ 0xAC, 0xDB, 0x35 }, 22);
    holding[107] = 0xAE41; holding[108] = 0x5652; holding[109] = 0x4340;
    input[8] = 0x000A;

    CHECK(exchange("11 01 00 13 00 25 0E 84", "11 01 05 CD 6B B2 0E 1B 45 E6"));        /* read coils */
    CHECK(exchange("11 02 00 C4 00 16 BA A9", "11 02 03 AC DB 35 20 18"));              /* read discrete inputs */
    CHECK(exchange("11 03 00 6B 00 03 76 87", "11 03 06 AE 41 56 52 43 40 49 AD"));     /* read holding */
    CHECK(exchange("11 04 00 08 00 01 B2 98", "11 04 02 00 0A F8 F4"));                 /* read input */
    CHECK(exchange("11 05 00 AC FF 00 4E 8B", "11 05 00 AC FF 00 4E 8B") && coils[172] == 1);
    CHECK(exchange("11 06 00 01 00 03 9A 9B", "11 06 00 01 00 03 9A 9B") && holding[1] == 3);
    CHECK(exchange("11 0F 00 13 00 0A 02 CD 01 BF 0B", "11 0F 00 13 00 0A 26 99"));
    {   /* coils 19..28 = CD 01: 1,0,1,1,0,0,1,1 then 1,0 */
        const uint8_t want[10] = { 1, 0, 1, 1, 0, 0, 1, 1, 1, 0 };
        CHECK(memcmp(coils + 19, want, 10) == 0);
    }
    CHECK(exchange("11 10 00 01 00 02 04 00 0A 01 02 C6 F0", "11 10 00 01 00 02 12 98"));
    CHECK(holding[1] == 0x000A && holding[2] == 0x0102);
    CHECK(slave.responses == 8 && slave.exceptions == 0);
}

static void master_builders(void)
{
    uint8_t f[300], w[300];
    size_t n, wl;
    n = mb_build_read(f, 0x11, MB_FC_READ_COILS, 19, 37);
    bytes(w, &wl, "11 01 00 13 00 25 0E 84");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    n = mb_build_read(f, 0x11, MB_FC_READ_HOLDING, 107, 3);
    bytes(w, &wl, "11 03 00 6B 00 03 76 87");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    n = mb_build_read(f, 0x11, MB_FC_READ_INPUT, 8, 1);
    bytes(w, &wl, "11 04 00 08 00 01 B2 98");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    n = mb_build_write_single(f, 0x11, MB_FC_WRITE_COIL, 172, 1);   /* any non-zero = ON = 0xFF00 */
    bytes(w, &wl, "11 05 00 AC FF 00 4E 8B");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    n = mb_build_write_single(f, 0x11, MB_FC_WRITE_REG, 1, 3);
    bytes(w, &wl, "11 06 00 01 00 03 9A 9B");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    n = mb_build_write_coils(f, 0x11, 19, 10, (const uint8_t[]){ 0xCD, 0x01 });
    bytes(w, &wl, "11 0F 00 13 00 0A 02 CD 01 BF 0B");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    n = mb_build_write_regs(f, 0x11, 1, 2, (const uint16_t[]){ 0x000A, 0x0102 });
    bytes(w, &wl, "11 10 00 01 00 02 04 00 0A 01 02 C6 F0");
    CHECK(n == wl && memcmp(f, w, n) == 0);
    /* limits */
    CHECK(mb_build_read(f, 1, MB_FC_READ_HOLDING, 0, 0) == 0);
    CHECK(mb_build_read(f, 1, MB_FC_READ_HOLDING, 0, 126) == 0 && mb_build_read(f, 1, MB_FC_READ_HOLDING, 0, 125) == 8);
    CHECK(mb_build_read(f, 1, MB_FC_READ_COILS, 0, 2001) == 0 && mb_build_read(f, 1, MB_FC_READ_COILS, 0, 2000) == 8);
    CHECK(mb_build_read(f, 1, MB_FC_READ_HOLDING, 0xFFFF, 2) == 0);   /* runs past the address space */
    CHECK(mb_build_write_regs(f, 1, 0, 124, (const uint16_t[124]){0}) == 0);
    CHECK(mb_build_read(f, 1, 7, 0, 1) == 0);
}

static void response_checks(void)
{
    uint8_t req[300], rsp[300];
    size_t rl, sl;
    mb_resp_t r;
    bytes(req, &rl, "11 03 00 6B 00 03 76 87");
    bytes(rsp, &sl, "11 03 06 AE 41 56 52 43 40 49 AD");
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_OK && r.qty == 3 && mb_resp_reg(&r, 0) == 0xAE41
          && mb_resp_reg(&r, 2) == 0x4340 && mb_resp_reg(&r, 3) == -1);
    rsp[5] ^= 1;
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_E_CRC);
    rsp[5] ^= 1;
    CHECK(mb_check_response(req, rl, rsp, sl - 3, &r) == MB_E_CRC || mb_check_response(req, rl, rsp, sl - 3, &r) == MB_E_LEN);
    bytes(rsp, &sl, "12 03 06 AE 41 56 52 43 40 00 00");   /* another station, CRC fixed up below */
    mb_append_crc(rsp, sl - 2);
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_E_ADDR);
    bytes(rsp, &sl, "11 04 06 AE 41 56 52 43 40 00 00");
    mb_append_crc(rsp, sl - 2);
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_E_FUNC);
    bytes(rsp, &sl, "11 03 04 AE 41 56 52 00 00");        /* byte count says 2 regs, request asked 3 */
    mb_append_crc(rsp, sl - 2);
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_E_LEN);
    bytes(rsp, &sl, "11 83 02 C1 34");
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_E_EXCEPTION && r.exception == MB_EX_ILLEGAL_ADDRESS);
    /* write echo must match */
    bytes(req, &rl, "11 06 00 01 00 03 9A 9B");
    bytes(rsp, &sl, "11 06 00 01 00 04 00 00");
    mb_append_crc(rsp, sl - 2);
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_E_ECHO);
    /* bits */
    bytes(req, &rl, "11 01 00 13 00 25 0E 84");
    bytes(rsp, &sl, "11 01 05 CD 6B B2 0E 1B 45 E6");
    CHECK(mb_check_response(req, rl, rsp, sl, &r) == MB_OK && r.qty == 37);
    CHECK(mb_resp_bit(&r, 0) == 1 && mb_resp_bit(&r, 1) == 0 && mb_resp_bit(&r, 2) == 1 && mb_resp_bit(&r, 36) == 1
          && mb_resp_bit(&r, 37) == -1);
}

static void exceptions_and_filters(void)
{
    /* unknown function; illegal address; illegal values */
    uint8_t req[16], rsp[300];
    size_t n;
    req[0] = 0x11; req[1] = 0x41; n = mb_append_crc(req, 2);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[1] == 0xC1 && rsp[2] == 1);
    n = mb_build_read(req, 0x11, MB_FC_READ_HOLDING, 5000, 1);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[1] == 0x83 && rsp[2] == MB_EX_ILLEGAL_ADDRESS);
    /* a read running past the model, and one past 0xFFFF, both illegal address */
    n = mb_build_read(req, 0x11, MB_FC_READ_HOLDING, 4090, 10);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_ADDRESS);
    req[0] = 0x11; req[1] = 3; req[2] = 0xFF; req[3] = 0xFF; req[4] = 0; req[5] = 2; n = mb_append_crc(req, 6);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_ADDRESS);
    /* quantity 0 and 126 registers, 2001 coils: illegal value */
    req[0] = 0x11; req[1] = 3; req[2] = 0; req[3] = 0; req[4] = 0; req[5] = 0; n = mb_append_crc(req, 6);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_VALUE);
    req[5] = 126; n = mb_append_crc(req, 6);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_VALUE);
    req[1] = 1; req[4] = 0x07; req[5] = 0xD1; n = mb_append_crc(req, 6);   /* 2001 coils */
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_VALUE);
    /* write single coil with a value other than 0000 / FF00 */
    req[1] = 5; req[2] = 0; req[3] = 1; req[4] = 0x12; req[5] = 0x34; n = mb_append_crc(req, 6);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_VALUE);
    /* write multiple: byte count inconsistent with the quantity, and with the frame length */
    req[1] = 0x10; req[2] = 0; req[3] = 1; req[4] = 0; req[5] = 2; req[6] = 3; memset(req + 7, 0, 4);
    n = mb_append_crc(req, 11);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_VALUE);
    req[6] = 4; n = mb_append_crc(req, 10);   /* frame one byte short */
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_VALUE);
    /* unused bits of the last coil byte are zero even if the model sets them */
    coils[56] = coils[57] = coils[58] = 1;
    n = mb_build_read(req, 0x11, MB_FC_READ_COILS, 19, 37);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 10 && rsp[7] == 0x1B);
    coils[56] = coils[57] = coils[58] = 0;
    /* the library rejects a range running past 0xFFFF even when the model does not check */
    lax_model = 1;
    n = mb_build_read(req, 0x11, MB_FC_READ_HOLDING, 0xFFFF, 2);
    CHECK(n == 0);   /* the builder refuses it; hand-made frames below */
    req[0] = 0x11; req[1] = 3; req[2] = 0xFF; req[3] = 0xFF; req[4] = 0; req[5] = 2; n = mb_append_crc(req, 6);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_ADDRESS);
    req[1] = 1; req[2] = 0xFF; req[3] = 0xF0; req[4] = 0; req[5] = 20; n = mb_append_crc(req, 6);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[2] == MB_EX_ILLEGAL_ADDRESS);
    n = mb_build_write_regs(req, 0x11, 0xFFFF, 2, (const uint16_t[]){ 1, 2 });
    CHECK(n == 0);   /* the builder refuses it too */
    lax_model = 0;
    /* a failing model gives exception 4, and a rejected write has no effect */
    fail_addr = 50;
    n = mb_build_read(req, 0x11, MB_FC_READ_INPUT, 48, 4);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && rsp[1] == 0x84 && rsp[2] == MB_EX_SLAVE_FAILURE);
    fail_addr = -1;
    uint16_t before = holding[10];
    n = mb_build_write_regs(req, 0x11, 4095, 2, (const uint16_t[]){ 1, 2 });
    CHECK(mb_slave_process(&slave, req, n, rsp) == 5 && holding[10] == before && holding[4095] != 1);

    /* filters: bad CRC, other station, too short, broadcast */
    n = mb_build_read(req, 0x11, MB_FC_READ_HOLDING, 0, 1);
    uint32_t crc_err = slave.crc_errors;
    req[3] ^= 0x40;
    CHECK(mb_slave_process(&slave, req, n, rsp) == 0 && slave.crc_errors == crc_err + 1);
    req[3] ^= 0x40;
    n = mb_build_read(req, 0x12, MB_FC_READ_HOLDING, 0, 1);
    CHECK(mb_slave_process(&slave, req, n, rsp) == 0 && slave.other_address >= 1);
    CHECK(mb_slave_process(&slave, req, 3, rsp) == 0);
    n = mb_build_write_single(req, 0, MB_FC_WRITE_REG, 20, 0x1234);   /* broadcast write: executed, not answered */
    CHECK(mb_slave_process(&slave, req, n, rsp) == 0 && holding[20] == 0x1234 && slave.broadcasts == 1);
    n = mb_build_read(req, 0, MB_FC_READ_HOLDING, 20, 1);             /* broadcast read: nothing */
    CHECK(mb_slave_process(&slave, req, n, rsp) == 0);
}

static void timing(void)
{
    CHECK(mb_t35_us(9600) == 4011 && mb_t15_us(9600) == 1719);      /* 11 bits: 1145.8 us per char */
    CHECK(mb_t35_us(19200) == 2006 && mb_t15_us(19200) == 860);
    CHECK(mb_t35_us(38400) == 1750 && mb_t15_us(38400) == 750);     /* fixed above 19200 */
    CHECK(mb_t35_us(115200) == 1750 && mb_t15_us(115200) == 750);
    CHECK(mb_t35_us(1200) == 32084);
    CHECK(mb_char_us(9600, 0, 1) == 1042 && mb_char_us(9600, 1, 1) == 1146 && mb_char_us(9600, 0, 2) == 1146);
}

static void feed(mb_rx_t *r, const uint8_t *f, size_t n, uint32_t *t, uint32_t char_us, uint32_t extra_gap_at, uint32_t extra)
{
    for (size_t i = 0; i < n; i++) {
        *t += char_us + (i == extra_gap_at ? extra : 0);
        const uint8_t *fr; uint16_t l;
        (void)mb_rx_poll(r, *t, &fr, &l);
        mb_rx_byte(r, f[i], *t);
    }
}

static void receiver(void)
{
    uint8_t f[8];
    size_t n = mb_build_read(f, 0x11, MB_FC_READ_HOLDING, 0, 1);
    mb_rx_t r;
    const uint8_t *fr; uint16_t l;
    uint32_t t = 1000;
    mb_rx_init(&r, 9600);
    /* a frame at the wire rate: ready only after t3.5 of silence */
    feed(&r, f, n, &t, 1146, 99, 0);
    CHECK(!mb_rx_poll(&r, t + 4010 - 1, &fr, &l));
    CHECK(mb_rx_poll(&r, t + 4011, &fr, &l) && l == n && memcmp(fr, f, n) == 0);
    mb_rx_release(&r);
    CHECK(!mb_rx_poll(&r, t + 100000, &fr, &l));
    /* a gap of 1.6 t1.5 inside a frame: dropped */
    t += 100000;
    feed(&r, f, n, &t, 1146, 4, 1719 + 1);
    CHECK(!mb_rx_poll(&r, t + 5000, &fr, &l) && r.bad_frames == 1);
    /* a gap just under t1.5 (the char time plus a little): fine */
    t += 100000;
    feed(&r, f, n, &t, 1146, 4, 500);
    CHECK(mb_rx_poll(&r, t + 5000, &fr, &l) && l == n);
    mb_rx_release(&r);
    /* two frames separated by more than t3.5: the first is delivered when the second starts */
    t += 100000;
    feed(&r, f, n, &t, 1146, 99, 0);
    t += 4100;
    CHECK(mb_rx_poll(&r, t, &fr, &l) && l == n);   /* the task is late: the frame is still intact */
    mb_rx_release(&r);
    /* too short and too long */
    t += 100000;
    feed(&r, f, 3, &t, 1146, 99, 0);
    CHECK(!mb_rx_poll(&r, t + 5000, &fr, &l) && r.bad_frames == 2);
    t += 100000;
    for (int i = 0; i < 300; i++) { t += 1146; mb_rx_byte(&r, (uint8_t)i, t); }
    CHECK(!mb_rx_poll(&r, t + 5000, &fr, &l) && r.bad_frames == 3);
    /* timestamps wrap at 2^32 us */
    mb_rx_init(&r, 9600);
    t = 0xFFFFFFFFu - 3000u;
    feed(&r, f, n, &t, 1146, 99, 0);
    CHECK(mb_rx_poll(&r, t + 4011, &fr, &l) && l == n);
    /* 38400 baud: fixed 750 / 1750 */
    mb_rx_init(&r, 38400);
    t = 5000;
    feed(&r, f, n, &t, 286, 99, 0);
    CHECK(!mb_rx_poll(&r, t + 1749, &fr, &l) && mb_rx_poll(&r, t + 1750, &fr, &l));
}

static void master_engine(void)
{
    mb_master_t m;
    uint8_t req[16];
    size_t rn;
    const uint8_t *tx; uint16_t txl;
    int res;
    mb_resp_t resp;
    mbm_init(&m, 100, 2);
    CHECK(m.state == MBM_IDLE && !mbm_pending_tx(&m, &tx, &txl));
    rn = mb_build_read(req, 0x11, MB_FC_READ_HOLDING, 107, 3);
    CHECK(mbm_submit(&m, req, (uint16_t)rn) == 0 && mbm_submit(&m, req, (uint16_t)rn) == MB_E_BUSY);
    CHECK(mbm_pending_tx(&m, &tx, &txl) && txl == rn && memcmp(tx, req, rn) == 0);
    mbm_tx_done(&m, 1000);
    CHECK(!mbm_pending_tx(&m, &tx, &txl) && !mbm_take_result(&m, &res, &resp));
    uint8_t good[] = { 0x11, 0x03, 0x06, 0xAE, 0x41, 0x56, 0x52, 0x43, 0x40, 0, 0 };
    mb_append_crc(good, 9);
    mbm_on_frame(&m, good, 11, 5000);
    CHECK(mbm_take_result(&m, &res, &resp) && res == MB_OK && mb_resp_reg(&resp, 1) == 0x5652 && m.ok == 1);
    CHECK(m.state == MBM_IDLE);

    /* timeout: 1 try + 2 retries = 3 transmissions, then MB_E_TIMEOUT */
    CHECK(mbm_submit(&m, req, (uint16_t)rn) == 0);
    uint32_t t = 10000;
    int sent = 0;
    for (int step = 0; step < 100 && !mbm_take_result(&m, &res, &resp); step++) {
        if (mbm_pending_tx(&m, &tx, &txl)) { sent++; mbm_tx_done(&m, t); }
        t += 50000;
        mbm_poll(&m, t);
        if (m.state == MBM_DONE) { CHECK(sent == 3); CHECK(mbm_take_result(&m, &res, &resp) && res == MB_E_TIMEOUT); break; }
    }
    CHECK(m.timeouts == 3 && m.retried == 2);
    /* the timeout is exactly 100 ms: 99.999 ms is still waiting */
    mbm_init(&m, 100, 0);
    mbm_submit(&m, req, (uint16_t)rn); mbm_pending_tx(&m, &tx, &txl); mbm_tx_done(&m, 7);
    mbm_poll(&m, 7 + 99999);
    CHECK(m.state == MBM_WAIT);
    mbm_poll(&m, 7 + 100000);
    CHECK(m.state == MBM_DONE && m.result == MB_E_TIMEOUT);

    /* a corrupted response is retried, then a good one completes */
    mbm_init(&m, 100, 2);
    mbm_submit(&m, req, (uint16_t)rn); mbm_pending_tx(&m, &tx, &txl); mbm_tx_done(&m, 0);
    good[4] ^= 1;
    mbm_on_frame(&m, good, 11, 1000);
    CHECK(m.state == MBM_TX && m.crc_errors == 1);
    good[4] ^= 1;
    mbm_pending_tx(&m, &tx, &txl); mbm_tx_done(&m, 2000);
    mbm_on_frame(&m, good, 11, 3000);
    CHECK(mbm_take_result(&m, &res, &resp) && res == MB_OK);

    /* an exception is a final answer: no retry */
    mbm_submit(&m, req, (uint16_t)rn); mbm_pending_tx(&m, &tx, &txl); mbm_tx_done(&m, 0);
    uint8_t ex[5] = { 0x11, 0x83, 0x02, 0, 0 };
    mb_append_crc(ex, 3);
    mbm_on_frame(&m, ex, 5, 1000);
    CHECK(mbm_take_result(&m, &res, &resp) && res == MB_E_EXCEPTION && resp.exception == 2 && m.exceptions == 1);
    CHECK(strcmp(mb_exception_str(resp.exception), "illegal data address") == 0);

    /* a frame while nothing is awaited is ignored */
    mbm_on_frame(&m, good, 11, 0);
    CHECK(m.state == MBM_IDLE);
    /* bad submissions */
    CHECK(mbm_submit(&m, req, 3) == MB_E_ARG);
    req[3] ^= 1;
    CHECK(mbm_submit(&m, req, (uint16_t)rn) == MB_E_ARG);   /* CRC wrong */
    /* broadcast: done after the settling time, no answer expected */
    rn = mb_build_write_single(req, 0, MB_FC_WRITE_REG, 1, 5);
    CHECK(mbm_submit(&m, req, (uint16_t)rn) == 0);
    mbm_pending_tx(&m, &tx, &txl); mbm_tx_done(&m, 0);
    mbm_poll(&m, 99999);
    CHECK(m.state == MBM_WAIT);
    mbm_poll(&m, 100000);
    CHECK(mbm_take_result(&m, &res, &resp) && res == MB_OK);
}

/* Randomized: master builders -> slave -> master checks, against a plain array model. */
static void random_consistency(void)
{
    srand(12345);
    memset(coils, 0, sizeof coils);
    memset(holding, 0, sizeof holding);
    static uint8_t shadow_c[4096];
    static uint16_t shadow_h[4096];
    memset(shadow_c, 0, sizeof shadow_c);
    memset(shadow_h, 0, sizeof shadow_h);
    uint8_t req[300], rsp[300];
    int bad = 0;
    for (int it = 0; it < 4000; it++) {
        uint16_t start = (uint16_t)(rand() % 3500), qty;
        int kind = rand() % 6;
        mb_resp_t r;
        size_t n, rn;
        switch (kind) {
        case 0: {
            qty = (uint16_t)(1 + rand() % 120);
            uint16_t v[123];
            for (int i = 0; i < qty; i++) { v[i] = (uint16_t)rand(); shadow_h[start + i] = v[i]; }
            n = mb_build_write_regs(req, 0x11, start, qty, v);
            rn = mb_slave_process(&slave, req, n, rsp);
            bad += mb_check_response(req, n, rsp, rn, &r) != MB_OK;
            break;
        }
        case 1: {
            qty = (uint16_t)(1 + rand() % 120);
            n = mb_build_read(req, 0x11, MB_FC_READ_HOLDING, start, qty);
            rn = mb_slave_process(&slave, req, n, rsp);
            bad += mb_check_response(req, n, rsp, rn, &r) != MB_OK;
            for (int i = 0; i < qty; i++) bad += mb_resp_reg(&r, i) != shadow_h[start + i];
            break;
        }
        case 2: {
            qty = (uint16_t)(1 + rand() % 400);
            uint8_t b[50] = { 0 };
            for (int i = 0; i < qty; i++) if (rand() & 1) { b[i / 8] |= (uint8_t)(1u << (i % 8)); shadow_c[start + i] = 1; } else shadow_c[start + i] = 0;
            n = mb_build_write_coils(req, 0x11, start, qty, b);
            rn = mb_slave_process(&slave, req, n, rsp);
            bad += mb_check_response(req, n, rsp, rn, &r) != MB_OK;
            break;
        }
        case 3: {
            qty = (uint16_t)(1 + rand() % 400);
            n = mb_build_read(req, 0x11, MB_FC_READ_COILS, start, qty);
            rn = mb_slave_process(&slave, req, n, rsp);
            bad += mb_check_response(req, n, rsp, rn, &r) != MB_OK;
            for (int i = 0; i < qty; i++) bad += mb_resp_bit(&r, i) != shadow_c[start + i];
            break;
        }
        case 4: {
            uint16_t v = (uint16_t)rand();
            shadow_h[start] = v;
            n = mb_build_write_single(req, 0x11, MB_FC_WRITE_REG, start, v);
            rn = mb_slave_process(&slave, req, n, rsp);
            bad += mb_check_response(req, n, rsp, rn, &r) != MB_OK;
            break;
        }
        default: {
            int on = rand() & 1;
            shadow_c[start] = (uint8_t)on;
            n = mb_build_write_single(req, 0x11, MB_FC_WRITE_COIL, start, (uint16_t)on);
            rn = mb_slave_process(&slave, req, n, rsp);
            bad += mb_check_response(req, n, rsp, rn, &r) != MB_OK;
            break;
        }
        }
    }
    CHECK(bad == 0);
}

/* Garbage never crashes the slave (ASan/UBSan are on) and never gets a response unless the CRC is right. */
static void fuzz(void)
{
    srand(777);
    uint8_t req[300], rsp[300];
    int answered_bad_crc = 0;
    for (int it = 0; it < 200000; it++) {
        size_t n = (size_t)(rand() % 260);
        for (size_t i = 0; i < n; i++) req[i] = (uint8_t)rand();
        if (n > 2 && (it & 1)) { req[0] = 0x11; req[1] = (uint8_t)(1 + rand() % 20); }
        int fix = it % 3 == 0 && n >= 4;
        if (fix) { size_t m = mb_append_crc(req, n - 2); (void)m; }
        size_t r = mb_slave_process(&slave, req, n, rsp);
        if (r && !fix) {
            /* answered without us fixing the CRC: only if the random CRC happened to be right */
            if (mb_crc(req, n - 2) != (uint16_t)(req[n - 2] | (req[n - 1] << 8))) answered_bad_crc++;
        }
    }
    CHECK(answered_bad_crc == 0);
}

int main(void)
{
    spec_examples();
    master_builders();
    response_checks();
    exceptions_and_filters();
    timing();
    receiver();
    master_engine();
    random_consistency();
    fuzz();
    CHECK(strcmp(mb_result_str(MB_E_TIMEOUT), "timeout") == 0);
    return CHECK_DONE();
}
