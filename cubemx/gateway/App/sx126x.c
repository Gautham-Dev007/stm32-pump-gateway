#include "sx126x.h"

#include <string.h>

static int wait_busy(sx_t *s)
{
    uint32_t t0 = s->io.ms(s->io.ctx);
    while (s->io.busy(s->io.ctx)) {
        if (s->io.ms(s->io.ctx) - t0 > SX_BUSY_TIMEOUT_MS) { s->busy_timeouts++; return -1; }
    }
    return 0;
}

/* one SPI transaction: opcode, n parameter bytes, then rn response bytes (preceded by the NOP slot in 'nops') */
static int xfer(sx_t *s, uint8_t op, const uint8_t *p, size_t n, uint8_t nops, uint8_t *rsp, size_t rn)
{
    uint8_t tx[64], rx[64];
    size_t total = 1 + n + nops + rn;
    if (total > sizeof tx) return -1;
    if (wait_busy(s) != 0) return -1;
    memset(tx, 0, total);
    tx[0] = op;
    if (n) memcpy(tx + 1, p, n);
    s->io.nss(s->io.ctx, 0);
    s->io.spi(s->io.ctx, tx, rx, total);
    s->io.nss(s->io.ctx, 1);
    s->cmds++;
    s->status = rx[1 < total ? 1 : 0];
    if (rn) memcpy(rsp, rx + 1 + n + nops, rn);
    return 0;
}

static int cmd(sx_t *s, uint8_t op, const uint8_t *p, size_t n) { return xfer(s, op, p, n, 0, NULL, 0); }

static int write_reg(sx_t *s, uint16_t addr, const uint8_t *d, size_t n)
{
    uint8_t b[34];
    if (n > 32) return -1;
    b[0] = (uint8_t)(addr >> 8); b[1] = (uint8_t)addr;
    memcpy(b + 2, d, n);
    return cmd(s, SX_OP_WRITE_REG, b, n + 2);
}

static int read_reg(sx_t *s, uint16_t addr, uint8_t *v)
{
    uint8_t a[2] = { (uint8_t)(addr >> 8), (uint8_t)addr };
    return xfer(s, SX_OP_READ_REG, a, 2, 1, v, 1);
}

void sx_setup(sx_t *s, const sx_io_t *io)
{
    memset(s, 0, sizeof *s);
    s->io = *io;
    s->sf = 7; s->cr = 1; s->preamble = 8; s->crc_on = 1; s->bw_hz = 125000; s->bw_code = 4;
}

int sx_bw_code(uint32_t bw)
{
    /* codes from sx126x.h: 500 kHz 6, 250 5, 125 4, 62.5 3, 41.7 10, 31.25 2, 20.8 9, 15.6 1, 10.4 8, 7.8 0 */
    switch (bw) {
    case 500000: return 6; case 250000: return 5; case 125000: return 4; case 62500: return 3;
    case 41670: return 10; case 31250: return 2; case 20830: return 9; case 15630: return 1;
    case 10420: return 8; case 7810: return 0;
    default: return -1;
    }
}

uint32_t sx_freq_to_steps(uint32_t f)
{
    /* sx126x_convert_freq_in_hz_to_pll_step: XTAL 32 MHz, step scaled 15625 (32e6 >> 11), 14 fractional bits */
    uint32_t whole = f / 15625u;
    uint32_t frac = f - whole * 15625u;
    return (whole << 14) + (((frac << 14) + (15625u / 2u)) / 15625u);
}

void sx_image_cal_bytes(uint32_t f, uint8_t out[2])
{
    /* band table of LoRaMac-node SX126xCalibrateImage; below 425 MHz it has no entry (unsupported here) */
    if (f > 900000000u) { out[0] = 0xE1; out[1] = 0xE9; }
    else if (f > 850000000u) { out[0] = 0xD7; out[1] = 0xDB; }
    else if (f > 770000000u) { out[0] = 0xC1; out[1] = 0xC5; }
    else if (f > 460000000u) { out[0] = 0x75; out[1] = 0x81; }
    else if (f > 425000000u) { out[0] = 0x6B; out[1] = 0x6F; }
    else { out[0] = out[1] = 0; }
}

bool sx_auto_ldro(uint8_t sf, uint32_t bw)
{
    /* low data rate optimisation when the symbol time exceeds 16 ms (Semtech recommendation; value not verified here) */
    return ((1000000ull << sf) / bw) > 16000ull;
}

uint32_t sx_airtime_ms_calc(uint8_t sf, uint32_t bw, uint8_t cr, uint16_t pre, bool crc, bool expl, bool ldro, uint8_t len)
{
    /* sx126x_get_lora_time_on_air_numerator (v2.3.2) */
    int32_t num = 8 * (int32_t)len + (crc ? 16 : 0) - 4 * (int32_t)sf + (expl ? 20 : 0);
    int32_t den;
    int32_t extra = 0;
    if (sf <= 6) den = 4 * sf;
    else { num += 8; den = ldro ? 4 * (sf - 2) : 4 * sf; }
    if (num < 0) num = 0;
    if (sf <= 6) extra = 2;
    int32_t inter = ((num + den - 1) / den) * (cr + 4) + pre + 12 + extra;
    uint64_t numerator = (uint64_t)(4 * inter + 1) << (sf - 2);
    return (uint32_t)((1000ull * numerator + bw - 1) / bw);
}

uint32_t sx_airtime_ms(const sx_t *s, uint8_t len)
{
    return sx_airtime_ms_calc(s->sf, s->bw_hz, s->cr, s->preamble, s->crc_on, true, s->ldro, len);
}

int sx_set_frequency(sx_t *s, uint32_t hz)
{
    uint8_t cal[2];
    sx_image_cal_bytes(hz, cal);
    if (cal[0] == 0) return -1;
    if (cmd(s, SX_OP_CALIBRATE_IMAGE, cal, 2) != 0) return -1;
    uint32_t st = sx_freq_to_steps(hz);
    uint8_t b[4] = { (uint8_t)(st >> 24), (uint8_t)(st >> 16), (uint8_t)(st >> 8), (uint8_t)st };
    return cmd(s, SX_OP_SET_RF_FREQ, b, 4);
}

int sx_set_sync(sx_t *s, uint16_t w)
{
    uint8_t b[2] = { (uint8_t)(w >> 8), (uint8_t)w };
    return write_reg(s, SX_REG_SYNCWORD, b, 2);
}

int sx_set_power(sx_t *s, int8_t dbm)
{
    /* SX1262 values of LoRaMac-node SX126xSetTxParams: clamp workaround, PA 0x04 0x07 0x00 0x01, power -9..22 */
    uint8_t v;
    if (read_reg(s, SX_REG_TX_CLAMP, &v) != 0) return -1;
    v |= (uint8_t)(0x0F << 1);
    if (write_reg(s, SX_REG_TX_CLAMP, &v, 1) != 0) return -1;
    const uint8_t pa[4] = { 0x04, 0x07, 0x00, 0x01 };
    if (cmd(s, SX_OP_SET_PA_CONFIG, pa, 4) != 0) return -1;
    if (dbm > 22) dbm = 22;
    if (dbm < -9) dbm = -9;
    const uint8_t tp[2] = { (uint8_t)dbm, 0x04 };      /* ramp code 4 = 200 us */
    return cmd(s, SX_OP_SET_TX_PARAMS, tp, 2);
}

int sx_set_lora(sx_t *s, uint8_t sf, uint32_t bw, uint8_t cr, uint16_t pre)
{
    int code = sx_bw_code(bw);
    if (code < 0 || sf < 5 || sf > 12 || cr < 1 || cr > 4) return -1;
    s->sf = sf; s->bw_hz = bw; s->bw_code = (uint8_t)code; s->cr = cr; s->preamble = pre;
    s->ldro = sx_auto_ldro(sf, bw);
    const uint8_t mp[4] = { sf, (uint8_t)code, cr, s->ldro };
    if (cmd(s, SX_OP_SET_MOD_PARAMS, mp, 4) != 0) return -1;
    /* modulation quality workaround for 500 kHz (LoRaMac-node RadioSetTxConfig) */
    uint8_t v;
    if (read_reg(s, SX_REG_TX_MODULATION, &v) != 0) return -1;
    v = (code == 6) ? (uint8_t)(v & ~(1u << 2)) : (uint8_t)(v | (1u << 2));
    return write_reg(s, SX_REG_TX_MODULATION, &v, 1);
}

static int set_packet(sx_t *s, uint8_t len)
{
    const uint8_t pp[6] = { (uint8_t)(s->preamble >> 8), (uint8_t)s->preamble, 0 /* explicit header */, len, s->crc_on, s->iq_inverted };
    return cmd(s, SX_OP_SET_PKT_PARAMS, pp, 6);
}

int sx_standby(sx_t *s) { const uint8_t m = 0; return cmd(s, SX_OP_SET_STANDBY, &m, 1); }
int sx_sleep(sx_t *s) { const uint8_t m = 0x04; return cmd(s, SX_OP_SET_SLEEP, &m, 1); }   /* warm start */

int sx_init(sx_t *s, uint32_t freq_hz, int8_t power)
{
    s->io.nreset(s->io.ctx, 0);
    s->io.delay_ms(s->io.ctx, 2);
    s->io.nreset(s->io.ctx, 1);
    s->io.delay_ms(s->io.ctx, 1);
    if (wait_busy(s) != 0) return -1;
    if (sx_standby(s) != 0) return -1;
    if (s->dcdc) { const uint8_t m = 1; if (cmd(s, SX_OP_SET_REG_MODE, &m, 1) != 0) return -1; }
    const uint8_t lora = 1;
    if (cmd(s, SX_OP_SET_PKT_TYPE, &lora, 1) != 0) return -1;
    if (sx_set_frequency(s, freq_hz) != 0) return -1;
    if (sx_set_lora(s, s->sf, s->bw_hz, s->cr, s->preamble) != 0) return -1;
    const uint8_t base[2] = { 0, 0 };
    if (cmd(s, SX_OP_SET_BUF_BASE, base, 2) != 0) return -1;
    if (sx_set_power(s, power) != 0) return -1;
    if (sx_set_sync(s, SX_SYNC_PRIVATE) != 0) return -1;
    /* TxDone, RxDone, CrcErr, Timeout on DIO1 */
    const uint16_t irq = SX_IRQ_TX_DONE | SX_IRQ_RX_DONE | SX_IRQ_CRC_ERR | SX_IRQ_TIMEOUT;
    const uint8_t di[8] = { (uint8_t)(irq >> 8), (uint8_t)irq, (uint8_t)(irq >> 8), (uint8_t)irq, 0, 0, 0, 0 };
    if (cmd(s, SX_OP_SET_DIO_IRQ, di, 8) != 0) return -1;
    return sx_irq_clear(s, SX_IRQ_ALL);
}

int sx_tx(sx_t *s, const uint8_t *data, uint8_t len)
{
    uint8_t b[33];
    if (len == 0 || len > 32) return -1;
    b[0] = 0;
    memcpy(b + 1, data, len);
    if (cmd(s, SX_OP_WRITE_BUFFER, b, (size_t)len + 1) != 0) return -1;
    if (set_packet(s, len) != 0) return -1;
    const uint8_t t[3] = { 0, 0, 0 };                    /* no TX timeout */
    return cmd(s, SX_OP_SET_TX, t, 3);
}

int sx_rx(sx_t *s, uint32_t timeout_ms)
{
    uint32_t steps = timeout_ms == 0 ? 0xFFFFFFu : timeout_ms * 64u;   /* one step = 15.625 us */
    if (timeout_ms != 0 && steps > 0xFFFFFEu) steps = 0xFFFFFEu;      /* 0xFFFFFF would mean continuous */
    if (set_packet(s, 0xFF) != 0) return -1;
    uint8_t v = 0x94;                                     /* default gain (RX boosted would be 0x96) */
    if (write_reg(s, SX_REG_RX_GAIN, &v, 1) != 0) return -1;
    const uint8_t t[3] = { (uint8_t)(steps >> 16), (uint8_t)(steps >> 8), (uint8_t)steps };
    return cmd(s, SX_OP_SET_RX, t, 3);
}

uint16_t sx_irq(sx_t *s)
{
    uint8_t r[2] = { 0, 0 };
    if (xfer(s, SX_OP_GET_IRQ, NULL, 0, 1, r, 2) != 0) return 0;
    return (uint16_t)((r[0] << 8) | r[1]);
}

int sx_irq_clear(sx_t *s, uint16_t m)
{
    const uint8_t b[2] = { (uint8_t)(m >> 8), (uint8_t)m };
    return cmd(s, SX_OP_CLEAR_IRQ, b, 2);
}

int sx_read_packet(sx_t *s, uint8_t *buf, uint8_t max, int *rssi, int *snr)
{
    uint8_t rb[2];
    if (xfer(s, SX_OP_GET_RX_BUF, NULL, 0, 1, rb, 2) != 0) return -1;
    uint8_t len = rb[0], start = rb[1];
    uint8_t ps[3];
    if (xfer(s, SX_OP_GET_PKT_STATUS, NULL, 0, 1, ps, 3) != 0) return -1;
    if (rssi) *rssi = -(int)ps[0] / 2;
    if (snr) *snr = ((int)(int8_t)ps[1] + 2) >> 2;       /* sx126x.c: (int8 + 2) >> 2 dB */
    if (len > max) return -1;
    if (len) {
        uint8_t a = start;
        if (xfer(s, SX_OP_READ_BUFFER, &a, 1, 1, buf, len) != 0) return -1;
    }
    return len;
}
