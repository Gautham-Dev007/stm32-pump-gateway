#include <math.h>
#include <string.h>

#include "check.h"
#include "sx126x.h"

#define MAXF 64
static struct {
    uint8_t f[MAXF][40];
    int len[MAXF];
    int n;
    uint8_t regs[0x10000];
    uint8_t buf[256];
    uint16_t irq;
    uint8_t rxlen, rxstart, ps[3];
    int busy_polls;       /* BUSY reads high this many more times */
    int busy_forever;
    int nss;              /* 1 = high */
    int nss_while_busy;
    uint32_t t;
    int resets, nreset_level, delays;
} F;

static void f_nss(void *c, int v)
{
    (void)c;
    if (!v && (F.busy_polls > 0 || F.busy_forever)) F.nss_while_busy++;
    F.nss = v;
}
static int f_busy(void *c)
{
    (void)c;
    if (F.busy_forever) return 1;
    if (F.busy_polls > 0) { F.busy_polls--; return 1; }
    return 0;
}
static void f_nreset(void *c, int v) { (void)c; if (!v) F.resets++; F.nreset_level = v; }
static uint32_t f_ms(void *c) { (void)c; return F.t += 5; }
static void f_delay(void *c, uint32_t ms) { (void)c; (void)ms; F.delays++; }
static void f_spi(void *c, const uint8_t *tx, uint8_t *rx, size_t n)
{
    (void)c;
    if (F.n < MAXF) { memcpy(F.f[F.n], tx, n); F.len[F.n] = (int)n; F.n++; }
    memset(rx, 0, n);
    rx[1 < n ? 1 : 0] = 0x2A;
    switch (tx[0]) {
    case 0x1D: for (size_t i = 4; i < n; i++) rx[i] = F.regs[((tx[1] << 8) | tx[2]) + (i - 4)]; break;
    case 0x0D: for (size_t i = 3; i < n; i++) F.regs[((tx[1] << 8) | tx[2]) + (i - 3)] = tx[i]; break;
    case 0x12: rx[2] = (uint8_t)(F.irq >> 8); rx[3] = (uint8_t)F.irq; break;
    case 0x13: rx[2] = F.rxlen; rx[3] = F.rxstart; break;
    case 0x14: rx[2] = F.ps[0]; rx[3] = F.ps[1]; rx[4] = F.ps[2]; break;
    case 0x1E: for (size_t i = 3; i < n; i++) rx[i] = F.buf[(tx[1] + (i - 3)) & 0xFF]; break;
    }
}

static sx_t S;
static void fresh(void)
{
    memset(&F, 0, sizeof F);
    F.nss = 1;
    sx_io_t io = { NULL, f_nss, f_busy, f_nreset, f_spi, f_ms, f_delay };
    sx_setup(&S, &io);
}

static bool frame_is(int i, const uint8_t *e, int n) { return i < F.n && F.len[i] == n && memcmp(F.f[i], e, (size_t)n) == 0; }

int main(void)
{
    /* ---- pure helpers ---- */
    CHECK(sx_freq_to_steps(865062500u) == 0x36110000u);
    CHECK(sx_freq_to_steps(868000000u) == 0x36400000u);
    for (uint32_t f = 865000000u; f <= 867000000u; f += 123457u) {      /* against the real-number formula f * 2^25 / 32e6 */
        double ref = (double)f * 33554432.0 / 32000000.0;
        CHECK(fabs((double)sx_freq_to_steps(f) - ref) <= 1.0);
    }
    uint8_t cal[2];
    sx_image_cal_bytes(865062500u, cal); CHECK(cal[0] == 0xD7 && cal[1] == 0xDB);
    sx_image_cal_bytes(915000000u, cal); CHECK(cal[0] == 0xE1 && cal[1] == 0xE9);
    sx_image_cal_bytes(433000000u, cal); CHECK(cal[0] == 0x6B && cal[1] == 0x6F);
    sx_image_cal_bytes(850000000u, cal); CHECK(cal[0] == 0xC1);                 /* the bands are "greater than" */
    sx_image_cal_bytes(850000001u, cal); CHECK(cal[0] == 0xD7);
    sx_image_cal_bytes(100000000u, cal); CHECK(cal[0] == 0);                    /* no band: refused by sx_set_frequency */
    CHECK(sx_bw_code(125000) == 4 && sx_bw_code(500000) == 6 && sx_bw_code(250000) == 5 && sx_bw_code(7810) == 0 && sx_bw_code(10420) == 8);
    CHECK(sx_bw_code(41670) == 10 && sx_bw_code(20830) == 9 && sx_bw_code(15630) == 1 && sx_bw_code(31250) == 2 && sx_bw_code(62500) == 3);
    CHECK(sx_bw_code(123456) == -1);
    /* time on air: SF7 125 kHz CR4/5, 8 preamble, explicit header, CRC, 10 bytes = 41.216 ms (the 41.2 ms of Semtech's calculator), rounded up */
    CHECK(sx_airtime_ms_calc(7, 125000, 1, 8, true, true, false, 10) == 42);
    CHECK(sx_airtime_ms_calc(12, 125000, 1, 8, true, true, true, 10) == 992);      /* SF12 with LDRO: 991.232 ms, rounded up */
    CHECK(sx_airtime_ms_calc(7, 500000, 1, 8, true, true, false, 10) == 11);       /* 10.304 ms */
    CHECK(sx_airtime_ms_calc(6, 125000, 1, 8, true, true, false, 10) == 22);        /* SF5/SF6: two extra preamble symbols, 4*SF denominator: 21.632 ms */
    CHECK(sx_airtime_ms_calc(7, 125000, 1, 8, true, true, false, 2) == 31);         /* 30.976 ms: the +8 of SF7 and above decides the symbol count here */
    CHECK(sx_airtime_ms_calc(7, 125000, 4, 8, true, true, false, 10) > sx_airtime_ms_calc(7, 125000, 1, 8, true, true, false, 10));   /* a higher coding rate takes longer */
    CHECK(sx_airtime_ms_calc(7, 125000, 1, 8, false, true, false, 10) < sx_airtime_ms_calc(7, 125000, 1, 8, true, true, false, 10));    /* no payload CRC is shorter or equal */
    CHECK(sx_airtime_ms_calc(7, 125000, 1, 8, true, true, false, 0) < sx_airtime_ms_calc(7, 125000, 1, 8, true, true, false, 24));
    CHECK(sx_auto_ldro(12, 125000) && sx_auto_ldro(11, 125000) && !sx_auto_ldro(10, 125000) && !sx_auto_ldro(7, 125000) && sx_auto_ldro(12, 250000) && !sx_auto_ldro(11, 250000));

    /* ---- commands ---- */
    fresh();
    CHECK(sx_standby(&S) == 0);
    CHECK(F.n == 1 && frame_is(0, (const uint8_t[]){ 0x80, 0x00 }, 2));
    CHECK(S.status == 0x2A);

    fresh();
    CHECK(sx_set_frequency(&S, 865062500u) == 0);
    CHECK(F.n == 2 && frame_is(0, (const uint8_t[]){ 0x98, 0xD7, 0xDB }, 3) && frame_is(1, (const uint8_t[]){ 0x86, 0x36, 0x11, 0x00, 0x00 }, 5));
    fresh();
    CHECK(sx_set_frequency(&S, 100000000u) == -1 && F.n == 0);

    fresh();
    F.regs[SX_REG_TX_MODULATION] = 0x00;
    CHECK(sx_set_lora(&S, 7, 125000, 1, 8) == 0);
    CHECK(frame_is(0, (const uint8_t[]){ 0x8B, 7, 4, 1, 0 }, 5));                    /* SF, BW code, CR, LDRO */
    CHECK(frame_is(1, (const uint8_t[]){ 0x1D, 0x08, 0x89, 0x00, 0x00 }, 5));        /* ReadRegister: address, NOP, data */
    CHECK(frame_is(2, (const uint8_t[]){ 0x0D, 0x08, 0x89, 0x04 }, 4));              /* 125 kHz: bit 2 set */
    fresh();
    F.regs[SX_REG_TX_MODULATION] = 0xFF;
    CHECK(sx_set_lora(&S, 9, 500000, 4, 10) == 0);
    CHECK(frame_is(0, (const uint8_t[]){ 0x8B, 9, 6, 4, 0 }, 5) && F.regs[SX_REG_TX_MODULATION] == 0xFB);   /* 500 kHz: bit 2 cleared */
    fresh();
    CHECK(sx_set_lora(&S, 12, 125000, 1, 8) == 0 && F.f[0][4] == 1);                  /* LDRO on at SF12/125 kHz */
    fresh();
    CHECK(sx_set_lora(&S, 4, 125000, 1, 8) == -1 && sx_set_lora(&S, 13, 125000, 1, 8) == -1 && sx_set_lora(&S, 7, 124000, 1, 8) == -1 &&
          sx_set_lora(&S, 7, 125000, 0, 8) == -1 && sx_set_lora(&S, 7, 125000, 5, 8) == -1 && F.n == 0);

    fresh();
    F.regs[SX_REG_TX_CLAMP] = 0x01;
    CHECK(sx_set_power(&S, 14) == 0);
    CHECK(F.regs[SX_REG_TX_CLAMP] == (0x01 | 0x1E));                                  /* clamp workaround: OR 0x0F << 1 */
    CHECK(frame_is(2, (const uint8_t[]){ 0x95, 0x04, 0x07, 0x00, 0x01 }, 5));        /* SX1262 PA configuration */
    CHECK(frame_is(3, (const uint8_t[]){ 0x8E, 14, 0x04 }, 3));
    fresh(); CHECK(sx_set_power(&S, 30) == 0 && F.f[3][1] == 22);
    fresh(); CHECK(sx_set_power(&S, -20) == 0 && F.f[3][1] == (uint8_t)-9);

    fresh();
    CHECK(sx_set_sync(&S, SX_SYNC_PRIVATE) == 0 && F.regs[0x0740] == 0x14 && F.regs[0x0741] == 0x24);
    fresh();
    CHECK(sx_set_sync(&S, SX_SYNC_PUBLIC) == 0 && F.regs[0x0740] == 0x34 && F.regs[0x0741] == 0x44);

    fresh();
    S.preamble = 8;
    const uint8_t pl[3] = { 0xC7, 0x11, 0x22 };
    CHECK(sx_tx(&S, pl, 3) == 0);
    CHECK(F.n == 3 && frame_is(0, (const uint8_t[]){ 0x0E, 0x00, 0xC7, 0x11, 0x22 }, 5));      /* WriteBuffer: offset, data */
    CHECK(frame_is(1, (const uint8_t[]){ 0x8C, 0x00, 0x08, 0x00, 0x03, 0x01, 0x00 }, 7));      /* preamble, explicit, length, CRC on, IQ standard */
    CHECK(frame_is(2, (const uint8_t[]){ 0x83, 0x00, 0x00, 0x00 }, 4));                        /* no TX time-out */
    fresh(); CHECK(sx_tx(&S, pl, 0) == -1 && sx_tx(&S, pl, 33) == -1 && F.n == 0);

    fresh();
    CHECK(sx_rx(&S, 100) == 0);
    CHECK(F.n == 3 && frame_is(0, (const uint8_t[]){ 0x8C, 0x00, 0x08, 0x00, 0xFF, 0x01, 0x00 }, 7));
    CHECK(F.regs[SX_REG_RX_GAIN] == 0x94);
    CHECK(frame_is(2, (const uint8_t[]){ 0x82, 0x00, 0x19, 0x00 }, 4));                        /* 100 ms = 6400 steps of 15.625 us */
    fresh(); CHECK(sx_rx(&S, 0) == 0 && frame_is(2, (const uint8_t[]){ 0x82, 0xFF, 0xFF, 0xFF }, 4));
    fresh(); CHECK(sx_rx(&S, 2000000) == 0 && frame_is(2, (const uint8_t[]){ 0x82, 0xFF, 0xFF, 0xFE }, 4));   /* capped below 'continuous' */

    fresh();
    F.irq = 0x0202;
    CHECK(sx_irq(&S) == 0x0202 && frame_is(0, (const uint8_t[]){ 0x12, 0x00, 0x00, 0x00 }, 4));
    CHECK(sx_irq_clear(&S, 0x03FF) == 0 && frame_is(1, (const uint8_t[]){ 0x02, 0x03, 0xFF }, 3));

    fresh();
    F.rxlen = 5; F.rxstart = 0x20; F.ps[0] = 0x78; F.ps[1] = 0x28; F.ps[2] = 0x7A;
    for (int i = 0; i < 5; i++) F.buf[0x20 + i] = (uint8_t)(0xA0 + i);
    uint8_t got[16]; int rssi = 0, snr = 0;
    CHECK(sx_read_packet(&S, got, sizeof got, &rssi, &snr) == 5);
    CHECK(got[0] == 0xA0 && got[4] == 0xA4);
    CHECK(rssi == -60 && snr == 10);                                                          /* -byte/2, (int8 + 2) >> 2 */
    CHECK(frame_is(0, (const uint8_t[]){ 0x13, 0, 0, 0 }, 4) && frame_is(1, (const uint8_t[]){ 0x14, 0, 0, 0, 0 }, 5));
    CHECK(frame_is(2, (const uint8_t[]){ 0x1E, 0x20, 0x00, 0, 0, 0, 0, 0 }, 8));            /* ReadBuffer: offset, NOP, data */
    fresh(); F.rxlen = 3; F.ps[1] = 0xF8;
    CHECK(sx_read_packet(&S, got, sizeof got, &rssi, &snr) == 3 && snr == -2);
    fresh(); F.rxlen = 20; CHECK(sx_read_packet(&S, got, 8, NULL, NULL) == -1);             /* does not fit */
    fresh(); F.rxlen = 9; CHECK(sx_read_packet(&S, got, 8, NULL, NULL) == -1);              /* one byte too long */
    fresh(); F.rxlen = 8; CHECK(sx_read_packet(&S, got, 8, NULL, NULL) == 8);              /* exactly fits */

    /* ---- BUSY: the host waits for it before every command, and gives up ---- */
    fresh();
    F.busy_polls = 5;
    CHECK(sx_standby(&S) == 0 && F.nss_while_busy == 0 && F.busy_polls == 0);
    fresh();
    F.busy_forever = 1;
    CHECK(sx_standby(&S) == -1 && S.busy_timeouts == 1 && F.n == 0 && F.nss == 1);        /* nothing sent, NSS untouched */
    CHECK(sx_init(&S, 865062500u, 14) == -1);

    /* ---- the whole start-up, in the order of LoRaMac-node's init ---- */
    fresh();
    CHECK(sx_init(&S, 865062500u, 14) == 0);
    CHECK(F.resets == 1 && F.nreset_level == 1);
    static const uint8_t op[] = { 0x80, 0x8A, 0x98, 0x86, 0x8B, 0x1D, 0x0D, 0x8F, 0x1D, 0x0D, 0x95, 0x8E, 0x0D, 0x08, 0x02 };
    CHECK(F.n == (int)sizeof op);
    for (int i = 0; i < (int)sizeof op && i < F.n; i++) CHECK(F.f[i][0] == op[i]);
    CHECK(frame_is(1, (const uint8_t[]){ 0x8A, 0x01 }, 2));                                   /* LoRa packet type */
    CHECK(frame_is(13, (const uint8_t[]){ 0x08, 0x02, 0x43, 0x02, 0x43, 0, 0, 0, 0 }, 9));   /* TxDone, RxDone, CrcErr, Timeout on DIO1 */
    CHECK(frame_is(14, (const uint8_t[]){ 0x02, 0x03, 0xFF }, 3));
    CHECK(F.nss_while_busy == 0);
    CHECK(F.regs[0x0740] == 0x14 && F.regs[0x0741] == 0x24);                                  /* private network sync word after start-up */
    fresh(); CHECK(sx_sleep(&S) == 0 && frame_is(0, (const uint8_t[]){ 0x84, 0x04 }, 2));       /* sleep with warm start */
    return CHECK_DONE();
}
