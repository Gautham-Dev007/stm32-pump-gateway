#ifndef SX126X_H
#define SX126X_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* opcodes */
#define SX_OP_SET_SLEEP        0x84
#define SX_OP_SET_STANDBY      0x80
#define SX_OP_SET_TX           0x83
#define SX_OP_SET_RX           0x82
#define SX_OP_SET_REG_MODE     0x96
#define SX_OP_CALIBRATE_IMAGE  0x98
#define SX_OP_SET_PA_CONFIG    0x95
#define SX_OP_WRITE_REG        0x0D
#define SX_OP_READ_REG         0x1D
#define SX_OP_WRITE_BUFFER     0x0E
#define SX_OP_READ_BUFFER      0x1E
#define SX_OP_SET_DIO_IRQ      0x08
#define SX_OP_GET_IRQ          0x12
#define SX_OP_CLEAR_IRQ        0x02
#define SX_OP_SET_RF_FREQ      0x86
#define SX_OP_SET_PKT_TYPE     0x8A
#define SX_OP_SET_TX_PARAMS    0x8E
#define SX_OP_SET_MOD_PARAMS   0x8B
#define SX_OP_SET_PKT_PARAMS   0x8C
#define SX_OP_SET_BUF_BASE     0x8F
#define SX_OP_GET_STATUS       0xC0
#define SX_OP_GET_RX_BUF       0x13
#define SX_OP_GET_PKT_STATUS   0x14
#define SX_OP_CLEAR_DEV_ERR    0x07
#define SX_OP_GET_DEV_ERR      0x17

/* registers */
#define SX_REG_SYNCWORD        0x0740
#define SX_REG_IQ_POLARITY     0x0736
#define SX_REG_TX_MODULATION   0x0889
#define SX_REG_TX_CLAMP        0x08D8
#define SX_REG_RX_GAIN         0x08AC

/* IRQ bits */
#define SX_IRQ_TX_DONE   (1u << 0)
#define SX_IRQ_RX_DONE   (1u << 1)
#define SX_IRQ_CRC_ERR   (1u << 6)
#define SX_IRQ_TIMEOUT   (1u << 9)
#define SX_IRQ_ALL       0x03FFu

#define SX_SYNC_PRIVATE  0x1424u
#define SX_SYNC_PUBLIC   0x3444u

typedef struct {
    void *ctx;
    void (*nss)(void *ctx, int level);                                      /* 0 = selected */
    int (*busy)(void *ctx);                                                 /* 1 = busy */
    void (*nreset)(void *ctx, int level);                                   /* 0 = reset */
    void (*spi)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t n);        /* full duplex */
    uint32_t (*ms)(void *ctx);
    void (*delay_ms)(void *ctx, uint32_t ms);
} sx_io_t;

typedef struct {
    sx_io_t io;
    uint8_t status;              /* status byte of the last command */
    uint32_t busy_timeouts;      /* BUSY stayed high for SX_BUSY_TIMEOUT_MS */
    uint32_t cmds;
    uint8_t sf, bw_code, cr, ldro, crc_on;
    uint16_t preamble;
    bool iq_inverted;
    bool dcdc;                   /* board-dependent: LDO unless set (chip default) */
    uint32_t bw_hz;
} sx_t;

#define SX_BUSY_TIMEOUT_MS 50

void sx_setup(sx_t *s, const sx_io_t *io);
/* reset + standby + LoRa packet type + image calibration + PA + IRQ setup; returns 0 or -1 (BUSY stuck) */
int sx_init(sx_t *s, uint32_t freq_hz, int8_t power_dbm);
int sx_set_frequency(sx_t *s, uint32_t freq_hz);
/* sf 5..12, bw_hz one of 7810..500000 (codes in sx_bw_code), cr 1..4 (4/5..4/8) */
int sx_set_lora(sx_t *s, uint8_t sf, uint32_t bw_hz, uint8_t cr, uint16_t preamble);
int sx_set_sync(sx_t *s, uint16_t word);
int sx_set_power(sx_t *s, int8_t dbm);
int sx_tx(sx_t *s, const uint8_t *data, uint8_t len);                      /* WriteBuffer + packet params + SetTx */
int sx_rx(sx_t *s, uint32_t timeout_ms);                                    /* 0 = continuous */
int sx_standby(sx_t *s);
int sx_sleep(sx_t *s);
uint16_t sx_irq(sx_t *s);
int sx_irq_clear(sx_t *s, uint16_t mask);
int sx_read_packet(sx_t *s, uint8_t *buf, uint8_t max, int *rssi_dbm, int *snr_db);   /* returns length or -1 */
uint32_t sx_airtime_ms(const sx_t *s, uint8_t payload_len);

/* pure helpers (unit-tested) */
int sx_bw_code(uint32_t bw_hz);                                             /* -1 if unsupported */
uint32_t sx_freq_to_steps(uint32_t hz);
void sx_image_cal_bytes(uint32_t freq_hz, uint8_t out[2]);                  /* returns bytes for the band */
uint32_t sx_airtime_ms_calc(uint8_t sf, uint32_t bw_hz, uint8_t cr, uint16_t preamble, bool crc, bool explicit_hdr, bool ldro, uint8_t len);
bool sx_auto_ldro(uint8_t sf, uint32_t bw_hz);

#endif
