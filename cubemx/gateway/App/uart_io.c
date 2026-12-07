#include "uart_io.h"

#include <string.h>

#include "board.h"
#include "ring.h"

#define RX_SIZE 512u
#define TX_SIZE 2048u

typedef struct {
    UART_HandleTypeDef *huart;
    const char *name;
    ring_t rx, tx;
    uint8_t rx_store[RX_SIZE];
    uint8_t tx_store[TX_SIZE];
    uint8_t rx_byte;
    volatile size_t tx_inflight;  /* bytes handed to HAL_UART_Transmit_IT, not yet completed */
    uio_stats_t stats;
    void (*rx_hook)(uint8_t byte);
} uio_t;

static uio_t ports[UIO_COUNT];

static uio_t *find(UART_HandleTypeDef *huart)
{
    for (int i = 0; i < (int)UIO_COUNT; i++) {
        if (ports[i].huart == huart) {
            return &ports[i];
        }
    }
    return NULL;
}

static void arm_rx(uio_t *p)
{
    (void)HAL_UART_Receive_IT(p->huart, &p->rx_byte, 1);
}

static void kick_tx(uio_t *p)
{
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    if (p->tx_inflight == 0u) {
        const uint8_t *data;
        size_t n = ring_peek_contiguous(&p->tx, &data);
        if (n > 0u) {
            if (n > 0xFFFFu) {
                n = 0xFFFFu;
            }
            if (HAL_UART_Transmit_IT(p->huart, (uint8_t *)data, (uint16_t)n) == HAL_OK) {
                p->tx_inflight = n;
            }
        }
    }
    __set_PRIMASK(primask);
}

void uio_init(void)
{
    static const struct { UART_HandleTypeDef *h; const char *name; } map[UIO_COUNT] = {
        [UIO_DEBUG] = { &huart2, "debug" },
        [UIO_MODEM] = { &huart1, "modem" },
        [UIO_RS485] = { &huart3, "rs485" },
        [UIO_ESP]   = { &huart6, "esp" },
    };
    for (int i = 0; i < (int)UIO_COUNT; i++) {
        uio_t *p = &ports[i];
        memset(&p->stats, 0, sizeof p->stats);
        p->huart = map[i].h;
        p->name = map[i].name;
        p->tx_inflight = 0;
        (void)ring_init(&p->rx, p->rx_store, RX_SIZE);
        (void)ring_init(&p->tx, p->tx_store, TX_SIZE);
        arm_rx(p);
    }
}

void uio_set_rx_hook(uio_port_t port, void (*hook)(uint8_t byte))
{
    ports[port].rx_hook = hook;
}

int uio_reconfigure(uio_port_t port, uint32_t baud, uint8_t parity, uint8_t stop_bits)
{
    uio_t *p = &ports[port];
    UART_HandleTypeDef *h = p->huart;
    (void)HAL_UART_Abort(h);
    h->Init.BaudRate = baud;
    h->Init.Parity = parity == 1u ? UART_PARITY_EVEN : parity == 2u ? UART_PARITY_ODD : UART_PARITY_NONE;
    h->Init.WordLength = parity ? UART_WORDLENGTH_9B : UART_WORDLENGTH_8B;   /* 8 data bits + parity */
    h->Init.StopBits = stop_bits == 2u ? UART_STOPBITS_2 : UART_STOPBITS_1;
    HAL_StatusTypeDef st = port == UIO_RS485 ? HAL_RS485Ex_Init(h, UART_DE_POLARITY_HIGH, 0, 0) : HAL_UART_Init(h);
    p->tx_inflight = 0;
    arm_rx(p);
    return st == HAL_OK ? 0 : -1;
}

size_t uio_tx_free(uio_port_t port)
{
    return ring_free(&ports[port].tx);
}

size_t uio_write(uio_port_t port, const void *data, size_t len)
{
    uio_t *p = &ports[port];
    size_t n = ring_write(&p->tx, (const uint8_t *)data, len);
    p->stats.tx_dropped += (uint32_t)(len - n);
    kick_tx(p);
    return n;
}

bool uio_getc(uio_port_t port, uint8_t *c)
{
    return ring_get(&ports[port].rx, c);
}

size_t uio_rx_available(uio_port_t port)
{
    return ring_used(&ports[port].rx);
}

size_t uio_tx_pending(uio_port_t port)
{
    return ring_used(&ports[port].tx);
}

void uio_get_stats(uio_port_t port, uio_stats_t *out)
{
    *out = ports[port].stats;
}

const char *uio_name(uio_port_t port)
{
    return ports[port].name;
}

/* ---- HAL callbacks (override the weak HAL definitions) ---- */

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
    uio_t *p = find(huart);
    if (p == NULL) {
        return;
    }
    if (p->rx_hook) {
        p->rx_hook(p->rx_byte);
        p->stats.rx_bytes++;
    } else if (ring_put(&p->rx, p->rx_byte)) {
        p->stats.rx_bytes++;
    } else {
        p->stats.rx_dropped++;
    }
    arm_rx(p);
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *huart)
{
    uio_t *p = find(huart);
    if (p == NULL) {
        return;
    }
    ring_skip(&p->tx, p->tx_inflight);
    p->stats.tx_bytes += (uint32_t)p->tx_inflight;
    p->tx_inflight = 0;
    kick_tx(p);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
    uio_t *p = find(huart);
    if (p == NULL) {
        return;
    }
    p->stats.errors++;
    /* HAL aborts the transfer on errors: re-arm reception, restart any pending transmit. */
    arm_rx(p);
    if (huart->gState == HAL_UART_STATE_READY) {
        p->tx_inflight = 0;
        kick_tx(p);
    }
}
