#ifndef RING_H
#define RING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *buf;
    uint16_t mask;              /* size - 1 */
    volatile uint16_t head;     /* next write position (producer) */
    volatile uint16_t tail;     /* next read position (consumer) */
    volatile uint32_t dropped;  /* bytes rejected because the buffer was full */
} ring_t;

/* size must be a power of two, 2..32768. Returns false otherwise. */
bool ring_init(ring_t *r, uint8_t *storage, uint16_t size);
size_t ring_used(const ring_t *r);
size_t ring_free(const ring_t *r);
bool ring_put(ring_t *r, uint8_t byte);                         /* false (and dropped++) if full */
size_t ring_write(ring_t *r, const uint8_t *data, size_t len); /* bytes accepted; rest dropped */
bool ring_get(ring_t *r, uint8_t *byte);                        /* false if empty */
/* Contiguous readable block starting at tail (for DMA/IT transmit), then ring_skip() it. */
size_t ring_peek_contiguous(const ring_t *r, const uint8_t **data);
void ring_skip(ring_t *r, size_t n);

#endif
