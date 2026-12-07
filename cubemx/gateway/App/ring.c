#include "ring.h"

bool ring_init(ring_t *r, uint8_t *storage, uint16_t size)
{
    if (size < 2u || (size & (size - 1u)) != 0u) {
        return false;
    }
    r->buf = storage;
    r->mask = (uint16_t)(size - 1u);
    r->head = 0;
    r->tail = 0;
    r->dropped = 0;
    return true;
}

size_t ring_used(const ring_t *r)
{
    return (size_t)((uint16_t)(r->head - r->tail) & r->mask);
}

size_t ring_free(const ring_t *r)
{
    return (size_t)r->mask - ring_used(r);
}

bool ring_put(ring_t *r, uint8_t byte)
{
    uint16_t head = r->head;
    uint16_t next = (uint16_t)((head + 1u) & r->mask);
    if (next == r->tail) {
        r->dropped++;
        return false;
    }
    r->buf[head] = byte;
    r->head = next;  /* publish after the data is written */
    return true;
}

size_t ring_write(ring_t *r, const uint8_t *data, size_t len)
{
    size_t n = 0;
    while (n < len && ring_put(r, data[n])) {
        n++;
    }
    if (n < len) {
        r->dropped += (uint32_t)(len - n - 1u);  /* ring_put already counted one */
    }
    return n;
}

bool ring_get(ring_t *r, uint8_t *byte)
{
    uint16_t tail = r->tail;
    if (tail == r->head) {
        return false;
    }
    *byte = r->buf[tail];
    r->tail = (uint16_t)((tail + 1u) & r->mask);
    return true;
}

size_t ring_peek_contiguous(const ring_t *r, const uint8_t **data)
{
    uint16_t head = r->head;
    uint16_t tail = r->tail;
    *data = &r->buf[tail];
    if (head >= tail) {
        return (size_t)(head - tail);
    }
    return (size_t)(r->mask + 1u - tail);  /* up to the end of storage */
}

void ring_skip(ring_t *r, size_t n)
{
    r->tail = (uint16_t)((r->tail + n) & r->mask);
}
