#include "modbus.h"

#include <string.h>

#include "crc.h"

#define BROADCAST_WAIT_US 100000u   /* master: settling time after a broadcast (no response comes) */

uint16_t mb_crc(const uint8_t *data, size_t len) { return crc16_modbus(data, len); }

size_t mb_append_crc(uint8_t *frame, size_t len)
{
    uint16_t c = mb_crc(frame, len);
    frame[len] = (uint8_t)(c & 0xFFu);   /* low byte first on the wire */
    frame[len + 1u] = (uint8_t)(c >> 8);
    return len + 2u;
}

static int crc_ok(const uint8_t *f, size_t len)
{
    return len >= 4u && mb_crc(f, len - 2u) == (uint16_t)(f[len - 2u] | (f[len - 1u] << 8));
}

uint32_t mb_t35_us(uint32_t baud)
{
    if (baud == 0u) return 1750u;
    return baud > 19200u ? 1750u : (38500000u + baud - 1u) / baud;   /* 3.5 chars of 11 bits */
}

uint32_t mb_t15_us(uint32_t baud)
{
    if (baud == 0u) return 750u;
    return baud > 19200u ? 750u : (16500000u + baud - 1u) / baud;    /* 1.5 chars of 11 bits */
}

uint32_t mb_char_us(uint32_t baud, uint8_t parity, uint8_t stop_bits)
{
    uint32_t bits = 1u + 8u + (parity ? 1u : 0u) + (stop_bits == 2u ? 2u : 1u);
    return baud ? (bits * 1000000u + baud - 1u) / baud : 0u;
}

const char *mb_result_str(int r)
{
    switch (r) {
    case MB_OK: return "ok";
    case MB_E_SHORT: return "response too short";
    case MB_E_CRC: return "CRC error";
    case MB_E_ADDR: return "response from another station";
    case MB_E_FUNC: return "function code mismatch";
    case MB_E_LEN: return "bad response length";
    case MB_E_ECHO: return "write echo mismatch";
    case MB_E_EXCEPTION: return "exception response";
    case MB_E_TIMEOUT: return "timeout";
    case MB_E_BUSY: return "master busy";
    case MB_E_ARG: return "bad request";
    default: return "?";
    }
}

const char *mb_exception_str(uint8_t ex)
{
    switch (ex) {
    case MB_EX_ILLEGAL_FUNCTION: return "illegal function";
    case MB_EX_ILLEGAL_ADDRESS: return "illegal data address";
    case MB_EX_ILLEGAL_VALUE: return "illegal data value";
    case MB_EX_SLAVE_FAILURE: return "slave device failure";
    default: return "exception";
    }
}

/* ---------------------------------------- receiver ---------------------------------------- */

void mb_rx_init(mb_rx_t *r, uint32_t baud)
{
    memset(r, 0, sizeof *r);
    r->t15 = mb_t15_us(baud);
    r->t35 = mb_t35_us(baud);
}

void mb_rx_byte(mb_rx_t *r, uint8_t b, uint32_t now_us)
{
    if (r->len > 0u && (uint32_t)(now_us - r->last_us) > r->t15) {
        r->bad = 1;   /* gap inside a frame */
    }
    if (r->len < MB_MAX_ADU) {
        r->buf[r->len++] = b;
    } else {
        r->bad = 1;
    }
    r->last_us = now_us;
}

int mb_rx_poll(mb_rx_t *r, uint32_t now_us, const uint8_t **frame, uint16_t *len)
{
    if (r->len == 0u || (uint32_t)(now_us - r->last_us) < r->t35) {
        return 0;
    }
    if (r->bad || r->len < 4u) {
        r->bad_frames++;
        mb_rx_release(r);
        return 0;
    }
    r->frames++;
    *frame = r->buf;
    *len = r->len;
    return 1;
}

void mb_rx_release(mb_rx_t *r)
{
    r->len = 0;
    r->bad = 0;
}

/* ------------------------------------------ slave ------------------------------------------ */

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static size_t exception_frame(uint8_t *rsp, uint8_t addr, uint8_t fc, uint8_t ex)
{
    rsp[0] = addr;
    rsp[1] = (uint8_t)(fc | 0x80u);
    rsp[2] = ex;
    return mb_append_crc(rsp, 3);
}

size_t mb_slave_process(mb_slave_t *s, const uint8_t *req, size_t len, uint8_t *rsp)
{
    s->frames++;
    if (len < 4u) {
        return 0;
    }
    if (!crc_ok(req, len)) {
        s->crc_errors++;
        return 0;
    }
    uint8_t addr = req[0], fc = req[1];
    int broadcast = addr == 0u;
    if (!broadcast && addr != s->addr) {
        s->other_address++;
        return 0;
    }
    if (broadcast) {
        s->broadcasts++;
    }
    size_t plen = len - 2u;   /* address + PDU */
    int ex = MB_EX_NONE;
    size_t rlen = 0;
    uint8_t *pd = rsp + 3;    /* read data starts after addr, fc, byte count */

    switch (fc) {
    case MB_FC_READ_COILS:
    case MB_FC_READ_DISCRETE: {
        if (plen != 6u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint16_t start = be16(req + 2), n = be16(req + 4);
        if (n < 1u || n > 2000u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        if ((uint32_t)start + n > 0x10000u) { ex = MB_EX_ILLEGAL_ADDRESS; break; }
        uint8_t nb = (uint8_t)((n + 7u) / 8u);
        memset(pd, 0, nb);
        ex = s->map->read_bits(s->ctx, fc == MB_FC_READ_COILS ? MB_TBL_COILS : MB_TBL_DISCRETE, start, n, pd);
        if (ex) break;
        if (n % 8u) pd[nb - 1u] &= (uint8_t)((1u << (n % 8u)) - 1u);   /* clear unused bits */
        rsp[0] = addr; rsp[1] = fc; rsp[2] = nb;
        rlen = 3u + nb;
        break;
    }
    case MB_FC_READ_HOLDING:
    case MB_FC_READ_INPUT: {
        if (plen != 6u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint16_t start = be16(req + 2), n = be16(req + 4);
        if (n < 1u || n > 125u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        if ((uint32_t)start + n > 0x10000u) { ex = MB_EX_ILLEGAL_ADDRESS; break; }
        uint16_t vals[125];
        ex = s->map->read_regs(s->ctx, fc == MB_FC_READ_HOLDING ? MB_TBL_HOLDING : MB_TBL_INPUT, start, n, vals);
        if (ex) break;
        rsp[0] = addr; rsp[1] = fc; rsp[2] = (uint8_t)(2u * n);
        for (uint16_t i = 0; i < n; i++) {
            pd[2u * i] = (uint8_t)(vals[i] >> 8);
            pd[2u * i + 1u] = (uint8_t)vals[i];
        }
        rlen = 3u + 2u * n;
        break;
    }
    case MB_FC_WRITE_COIL: {
        if (plen != 6u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint16_t a = be16(req + 2), v = be16(req + 4);
        if (v != 0x0000u && v != 0xFF00u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint8_t bit = v ? 1u : 0u;
        ex = s->map->write_bits(s->ctx, a, 1, &bit);
        if (ex) break;
        memcpy(rsp, req, 6);
        rlen = 6;
        break;
    }
    case MB_FC_WRITE_REG: {
        if (plen != 6u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint16_t a = be16(req + 2), v = be16(req + 4);
        ex = s->map->write_regs(s->ctx, a, 1, &v);
        if (ex) break;
        memcpy(rsp, req, 6);
        rlen = 6;
        break;
    }
    case MB_FC_WRITE_COILS: {
        if (plen < 7u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint16_t start = be16(req + 2), n = be16(req + 4);
        uint8_t bc = req[6];
        if (n < 1u || n > 1968u || bc != (n + 7u) / 8u || plen != 7u + bc) { ex = MB_EX_ILLEGAL_VALUE; break; }
        if ((uint32_t)start + n > 0x10000u) { ex = MB_EX_ILLEGAL_ADDRESS; break; }
        ex = s->map->write_bits(s->ctx, start, n, req + 7);
        if (ex) break;
        memcpy(rsp, req, 6);
        rlen = 6;
        break;
    }
    case MB_FC_WRITE_REGS: {
        if (plen < 7u) { ex = MB_EX_ILLEGAL_VALUE; break; }
        uint16_t start = be16(req + 2), n = be16(req + 4);
        uint8_t bc = req[6];
        if (n < 1u || n > 123u || bc != 2u * n || plen != 7u + bc) { ex = MB_EX_ILLEGAL_VALUE; break; }
        if ((uint32_t)start + n > 0x10000u) { ex = MB_EX_ILLEGAL_ADDRESS; break; }
        uint16_t vals[123];
        for (uint16_t i = 0; i < n; i++) vals[i] = be16(req + 7 + 2u * i);
        ex = s->map->write_regs(s->ctx, start, n, vals);
        if (ex) break;
        memcpy(rsp, req, 6);
        rlen = 6;
        break;
    }
    default:
        ex = MB_EX_ILLEGAL_FUNCTION;
        break;
    }

    if (broadcast) {
        return 0;   /* executed (writes), never answered */
    }
    if (ex) {
        s->exceptions++;
        s->responses++;
        return exception_frame(rsp, addr, fc, (uint8_t)ex);
    }
    s->responses++;
    return mb_append_crc(rsp, rlen);
}

/* ---------------------------------------- master ---------------------------------------- */

static size_t put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
    return 2;
}

size_t mb_build_read(uint8_t *out, uint8_t addr, uint8_t fc, uint16_t start, uint16_t qty)
{
    if (fc < MB_FC_READ_COILS || fc > MB_FC_READ_INPUT) return 0;
    uint16_t max = fc <= MB_FC_READ_DISCRETE ? 2000u : 125u;
    if (qty < 1u || qty > max || (uint32_t)start + qty > 0x10000u) return 0;
    out[0] = addr; out[1] = fc;
    put16(out + 2, start);
    put16(out + 4, qty);
    return mb_append_crc(out, 6);
}

size_t mb_build_write_single(uint8_t *out, uint8_t addr, uint8_t fc, uint16_t start, uint16_t value)
{
    if (fc != MB_FC_WRITE_COIL && fc != MB_FC_WRITE_REG) return 0;
    if (fc == MB_FC_WRITE_COIL) value = value ? 0xFF00u : 0x0000u;
    out[0] = addr; out[1] = fc;
    put16(out + 2, start);
    put16(out + 4, value);
    return mb_append_crc(out, 6);
}

size_t mb_build_write_regs(uint8_t *out, uint8_t addr, uint16_t start, uint16_t qty, const uint16_t *vals)
{
    if (qty < 1u || qty > 123u || (uint32_t)start + qty > 0x10000u) return 0;
    out[0] = addr; out[1] = MB_FC_WRITE_REGS;
    put16(out + 2, start);
    put16(out + 4, qty);
    out[6] = (uint8_t)(2u * qty);
    for (uint16_t i = 0; i < qty; i++) put16(out + 7 + 2u * i, vals[i]);
    return mb_append_crc(out, 7u + 2u * qty);
}

size_t mb_build_write_coils(uint8_t *out, uint8_t addr, uint16_t start, uint16_t qty, const uint8_t *bits)
{
    if (qty < 1u || qty > 1968u || (uint32_t)start + qty > 0x10000u) return 0;
    uint8_t nb = (uint8_t)((qty + 7u) / 8u);
    out[0] = addr; out[1] = MB_FC_WRITE_COILS;
    put16(out + 2, start);
    put16(out + 4, qty);
    out[6] = nb;
    memcpy(out + 7, bits, nb);
    if (qty % 8u) out[6u + nb] &= (uint8_t)((1u << (qty % 8u)) - 1u);
    return mb_append_crc(out, 7u + nb);
}

int mb_resp_reg(const mb_resp_t *r, unsigned i)
{
    if (!r->data || 2u * i + 1u >= r->bytes) return -1;
    return (r->data[2u * i] << 8) | r->data[2u * i + 1u];
}

int mb_resp_bit(const mb_resp_t *r, unsigned i)
{
    if (!r->data || i >= r->qty || i / 8u >= r->bytes) return -1;
    return (r->data[i / 8u] >> (i % 8u)) & 1;
}

int mb_check_response(const uint8_t *req, size_t reqlen, const uint8_t *rsp, size_t rsplen, mb_resp_t *out)
{
    memset(out, 0, sizeof *out);
    if (reqlen < 8u) return MB_E_ARG;
    if (rsplen < 5u) return MB_E_SHORT;
    if (!crc_ok(rsp, rsplen)) return MB_E_CRC;
    out->addr = req[0];
    out->fc = req[1];
    out->start = be16(req + 2);
    if (rsp[0] != req[0]) return MB_E_ADDR;
    if (rsp[1] == (uint8_t)(req[1] | 0x80u)) {
        if (rsplen != 5u) return MB_E_LEN;
        out->exception = rsp[2];
        return MB_E_EXCEPTION;
    }
    if (rsp[1] != req[1]) return MB_E_FUNC;
    switch (req[1]) {
    case MB_FC_READ_COILS:
    case MB_FC_READ_DISCRETE: {
        uint16_t n = be16(req + 4);
        uint8_t nb = (uint8_t)((n + 7u) / 8u);
        if (rsp[2] != nb || rsplen != 5u + nb) return MB_E_LEN;
        out->qty = n; out->data = rsp + 3; out->bytes = nb;
        return MB_OK;
    }
    case MB_FC_READ_HOLDING:
    case MB_FC_READ_INPUT: {
        uint16_t n = be16(req + 4);
        if (rsp[2] != 2u * n || rsplen != 5u + 2u * n) return MB_E_LEN;
        out->qty = n; out->data = rsp + 3; out->bytes = rsp[2];
        return MB_OK;
    }
    case MB_FC_WRITE_COIL:
    case MB_FC_WRITE_REG:
    case MB_FC_WRITE_COILS:
    case MB_FC_WRITE_REGS:
        if (rsplen != 8u) return MB_E_LEN;
        if (memcmp(rsp + 2, req + 2, 4) != 0) return MB_E_ECHO;   /* address and value / quantity */
        out->qty = be16(req + 4);
        return MB_OK;
    default:
        return MB_E_FUNC;
    }
}

/* --------------------------------------- master engine --------------------------------------- */

void mbm_init(mb_master_t *m, uint32_t timeout_ms, uint8_t retries)
{
    memset(m, 0, sizeof *m);
    m->timeout_us = timeout_ms * 1000u;
    m->retries = retries;
}

int mbm_submit(mb_master_t *m, const uint8_t *frame, uint16_t len)
{
    if (m->state != MBM_IDLE) return MB_E_BUSY;
    if (len < 8u || len > MB_MAX_ADU || !crc_ok(frame, len)) return MB_E_ARG;
    memcpy(m->req, frame, len);
    m->reqlen = len;
    m->rsplen = 0;
    m->tries = 0;
    m->requests++;
    m->state = MBM_TX;
    return 0;
}

int mbm_pending_tx(mb_master_t *m, const uint8_t **frame, uint16_t *len)
{
    if (m->state != MBM_TX) return 0;
    *frame = m->req;
    *len = m->reqlen;
    return 1;
}

void mbm_tx_done(mb_master_t *m, uint32_t now_us)
{
    if (m->state != MBM_TX) return;
    m->t_sent = now_us;
    m->tries++;
    m->state = MBM_WAIT;
}

static void finish(mb_master_t *m, int result)
{
    m->result = result;
    m->state = MBM_DONE;
    if (result == MB_OK) m->ok++;
}

static void fail_or_retry(mb_master_t *m, int why)
{
    if (m->tries <= m->retries) {
        m->retried++;
        m->state = MBM_TX;
    } else {
        finish(m, why);
    }
}

void mbm_on_frame(mb_master_t *m, const uint8_t *frame, uint16_t len, uint32_t now_us)
{
    (void)now_us;
    if (m->state != MBM_WAIT) return;
    uint16_t n = len > MB_MAX_ADU ? (uint16_t)MB_MAX_ADU : len;
    memcpy(m->rsp, frame, n);
    m->rsplen = n;
    int r = mb_check_response(m->req, m->reqlen, m->rsp, m->rsplen, &m->resp);
    if (r == MB_OK) {
        finish(m, MB_OK);
    } else if (r == MB_E_EXCEPTION) {
        m->exceptions++;
        finish(m, MB_E_EXCEPTION);   /* a definite answer: no retry */
    } else {
        if (r == MB_E_CRC) m->crc_errors++;
        fail_or_retry(m, r);         /* line noise or a stray frame: try again */
    }
}

void mbm_poll(mb_master_t *m, uint32_t now_us)
{
    if (m->state != MBM_WAIT) return;
    uint32_t waited = (uint32_t)(now_us - m->t_sent);
    if (m->req[0] == 0u) {            /* broadcast: no answer expected */
        if (waited >= BROADCAST_WAIT_US) finish(m, MB_OK);
        return;
    }
    if (waited >= m->timeout_us) {
        m->timeouts++;
        fail_or_retry(m, MB_E_TIMEOUT);
    }
}

int mbm_take_result(mb_master_t *m, int *result, mb_resp_t *out)
{
    if (m->state != MBM_DONE) return 0;
    *result = m->result;
    if (out) *out = m->resp;
    m->state = MBM_IDLE;
    return 1;
}
