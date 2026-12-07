#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t total;
    uint8_t fill;
} sha256_t;

void sha256_init(sha256_t *c);
void sha256_update(sha256_t *c, const void *data, size_t len);
void sha256_final(sha256_t *c, uint8_t out[32]);
void sha256(const void *data, size_t len, uint8_t out[32]);
void hmac_sha256(const void *key, size_t keylen, const void *msg, size_t msglen, uint8_t out[32]);
/* Compares two byte strings in time that does not depend on where they differ. */
int ct_equal(const void *a, const void *b, size_t n);
void hex_encode(const uint8_t *in, size_t n, char *out);   /* 2n chars + NUL, lower case */

#endif
