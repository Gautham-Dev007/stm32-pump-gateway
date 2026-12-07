#ifndef UART_IO_H
#define UART_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    UIO_DEBUG = 0,  /* USART2: console + log */
    UIO_MODEM,      /* USART1: EC200U */
    UIO_RS485,      /* USART3: Modbus RTU */
    UIO_ESP,        /* USART6: ESP32 ESP-AT */
    UIO_COUNT
} uio_port_t;

typedef struct {
    uint32_t rx_bytes, tx_bytes;
    uint32_t rx_dropped, tx_dropped;  /* ring full */
    uint32_t errors;                  /* HAL error callbacks (overrun, framing, noise) */
} uio_stats_t;

void uio_set_rx_hook(uio_port_t port, void (*hook)(uint8_t byte));
/* Changes the line settings of a port at run time (baud, parity 0/1/2, stop bits 1/2). 0 = ok. */
int uio_reconfigure(uio_port_t port, uint32_t baud, uint8_t parity, uint8_t stop_bits);

void uio_init(void);
size_t uio_write(uio_port_t port, const void *data, size_t len);  /* bytes queued */
bool uio_getc(uio_port_t port, uint8_t *c);
size_t uio_rx_available(uio_port_t port);
size_t uio_tx_pending(uio_port_t port);
size_t uio_tx_free(uio_port_t port);     /* bytes uio_write would accept without dropping */
void uio_get_stats(uio_port_t port, uio_stats_t *out);
const char *uio_name(uio_port_t port);

#endif
