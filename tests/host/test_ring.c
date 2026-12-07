#include <string.h>
#include "check.h"
#include "ring.h"

int main(void)
{
    ring_t r;
    uint8_t st[8], b;

    CHECK(!ring_init(&r, st, 6));      /* not a power of two */
    CHECK(!ring_init(&r, st, 1));
    CHECK(ring_init(&r, st, 8));
    CHECK(ring_used(&r) == 0 && ring_free(&r) == 7);
    CHECK(!ring_get(&r, &b));          /* empty */

    /* fill to capacity (size - 1), then overflow is rejected and counted */
    for (int i = 0; i < 7; i++) CHECK(ring_put(&r, (uint8_t)i));
    CHECK(ring_free(&r) == 0);
    CHECK(!ring_put(&r, 99));
    CHECK(r.dropped == 1);
    for (int i = 0; i < 7; i++) { CHECK(ring_get(&r, &b)); CHECK(b == i); }
    CHECK(!ring_get(&r, &b));

    /* wrap-around: indices cross the end of storage many times, FIFO order preserved */
    uint8_t expect = 0, val = 0;
    for (int round = 0; round < 100; round++) {
        for (int k = 0; k < 5; k++) CHECK(ring_put(&r, val++));
        for (int k = 0; k < 5; k++) { CHECK(ring_get(&r, &b)); CHECK(b == expect); expect++; }
    }

    /* ring_write accepts what fits and counts the rest as dropped */
    ring_init(&r, st, 8);
    const uint8_t msg[10] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
    CHECK(ring_write(&r, msg, 10) == 7);
    CHECK(r.dropped == 3);

    /* contiguous peek stops at the end of storage, then continues from the start */
    ring_init(&r, st, 8);
    for (int i = 0; i < 6; i++) ring_put(&r, (uint8_t)i);
    for (int i = 0; i < 6; i++) ring_get(&r, &b);      /* head = tail = 6 */
    for (int i = 0; i < 5; i++) ring_put(&r, (uint8_t)(10 + i));  /* occupies 6,7,0,1,2 */
    const uint8_t *p;
    size_t n = ring_peek_contiguous(&r, &p);
    CHECK(n == 2 && p[0] == 10 && p[1] == 11);
    ring_skip(&r, n);
    n = ring_peek_contiguous(&r, &p);
    CHECK(n == 3 && p[0] == 12 && p[2] == 14);
    ring_skip(&r, n);
    CHECK(ring_used(&r) == 0);
    n = ring_peek_contiguous(&r, &p);
    CHECK(n == 0);

    return CHECK_DONE();
}
