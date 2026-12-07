#ifndef MODBUS_H
#define MODBUS_H

#include <stddef.h>
#include <stdint.h>

#define MB_MAX_ADU 256u   /* address + PDU (253) + CRC */

enum { MB_FC_READ_COILS = 1, MB_FC_READ_DISCRETE = 2, MB_FC_READ_HOLDING = 3, MB_FC_READ_INPUT = 4,
       MB_FC_WRITE_COIL = 5, MB_FC_WRITE_REG = 6, MB_FC_WRITE_COILS = 15, MB_FC_WRITE_REGS = 16 };
enum { MB_EX_NONE = 0, MB_EX_ILLEGAL_FUNCTION = 1, MB_EX_ILLEGAL_ADDRESS = 2, MB_EX_ILLEGAL_VALUE = 3,
       MB_EX_SLAVE_FAILURE = 4 };

/* Results of the master side. */
enum { MB_OK = 0, MB_E_SHORT = -1, MB_E_CRC = -2, MB_E_ADDR = -3, MB_E_FUNC = -4, MB_E_LEN = -5,
       MB_E_ECHO = -6, MB_E_EXCEPTION = -7, MB_E_TIMEOUT = -8, MB_E_BUSY = -9, MB_E_ARG = -10 };
const char *mb_result_str(int r);
const char *mb_exception_str(uint8_t ex);

uint16_t mb_crc(const uint8_t *data, size_t len);                 /* CRC-16/Modbus */
size_t mb_append_crc(uint8_t *frame, size_t len);                 /* returns len + 2 */
uint32_t mb_t35_us(uint32_t baud);
uint32_t mb_t15_us(uint32_t baud);

uint32_t mb_char_us(uint32_t baud, uint8_t parity, uint8_t stop_bits);

/* ---- receiver: bytes with timestamps -> frames ---- */
typedef struct {
    uint8_t buf[MB_MAX_ADU];
    uint16_t len;
    uint32_t last_us;
    uint32_t t15, t35;
    uint8_t bad;               /* gap > t1.5 or overflow inside the current frame */
    uint32_t frames, bad_frames;
} mb_rx_t;

void mb_rx_init(mb_rx_t *r, uint32_t baud);

void mb_rx_byte(mb_rx_t *r, uint8_t b, uint32_t now_us);

int mb_rx_poll(mb_rx_t *r, uint32_t now_us, const uint8_t **frame, uint16_t *len);
void mb_rx_release(mb_rx_t *r);

/* ---- slave ---- */
typedef enum { MB_TBL_COILS, MB_TBL_DISCRETE, MB_TBL_HOLDING, MB_TBL_INPUT } mb_table_t;

typedef struct {
    int (*read_bits)(void *ctx, mb_table_t tbl, uint16_t addr, uint16_t n, uint8_t *bits);
    int (*read_regs)(void *ctx, mb_table_t tbl, uint16_t addr, uint16_t n, uint16_t *vals);
    int (*write_bits)(void *ctx, uint16_t addr, uint16_t n, const uint8_t *bits);
    int (*write_regs)(void *ctx, uint16_t addr, uint16_t n, const uint16_t *vals);
} mb_map_t;

typedef struct {
    uint8_t addr;              /* 1..247 */
    const mb_map_t *map;
    void *ctx;
    uint32_t frames, crc_errors, other_address, exceptions, responses, broadcasts;
} mb_slave_t;

size_t mb_slave_process(mb_slave_t *s, const uint8_t *req, size_t len, uint8_t *rsp);

/* ---- master: request builders ---- */
size_t mb_build_read(uint8_t *out, uint8_t addr, uint8_t fc, uint16_t start, uint16_t qty);
size_t mb_build_write_single(uint8_t *out, uint8_t addr, uint8_t fc, uint16_t start, uint16_t value);
size_t mb_build_write_regs(uint8_t *out, uint8_t addr, uint16_t start, uint16_t qty, const uint16_t *vals);
size_t mb_build_write_coils(uint8_t *out, uint8_t addr, uint16_t start, uint16_t qty, const uint8_t *bits);

typedef struct {
    uint8_t addr, fc, exception;
    uint16_t start, qty;       /* from the request */
    const uint8_t *data;       /* reads: the data bytes inside the response frame */
    uint8_t bytes;
} mb_resp_t;
int mb_resp_reg(const mb_resp_t *r, unsigned i);   /* i-th 16-bit register, -1 out of range */
int mb_resp_bit(const mb_resp_t *r, unsigned i);   /* i-th bit, -1 out of range */

/* Validates a response against the request it answers. */
int mb_check_response(const uint8_t *req, size_t reqlen, const uint8_t *rsp, size_t rsplen, mb_resp_t *out);

/* ---- master engine: one request in flight, timeout and retries, no blocking ---- */
typedef enum { MBM_IDLE = 0, MBM_TX, MBM_WAIT, MBM_DONE } mbm_state_t;

typedef struct {
    mbm_state_t state;
    uint8_t req[MB_MAX_ADU];
    uint16_t reqlen;
    uint8_t rsp[MB_MAX_ADU];
    uint16_t rsplen;
    uint8_t tries, retries;
    uint32_t timeout_us, turnaround_us;
    uint32_t t_sent;
    int result;
    mb_resp_t resp;
    uint32_t requests, ok, timeouts, crc_errors, exceptions, retried;
} mb_master_t;

void mbm_init(mb_master_t *m, uint32_t timeout_ms, uint8_t retries);
int mbm_submit(mb_master_t *m, const uint8_t *frame, uint16_t len);   /* 0, or MB_E_BUSY / MB_E_ARG */
int mbm_pending_tx(mb_master_t *m, const uint8_t **frame, uint16_t *len);   /* 1: send this now */
void mbm_tx_done(mb_master_t *m, uint32_t now_us);     /* the last byte has left the UART */
void mbm_on_frame(mb_master_t *m, const uint8_t *frame, uint16_t len, uint32_t now_us);
void mbm_poll(mb_master_t *m, uint32_t now_us);        /* timeouts and retries */

int mbm_take_result(mb_master_t *m, int *result, mb_resp_t *out);

#endif
