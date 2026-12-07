#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "sha256.h"
#include "sha256_vectors.h"

static int unhex(const char *h, uint8_t *out, size_t max)
{
    size_t n = strlen(h) / 2;
    if (n > max) return -1;
    for (size_t i = 0; i < n; i++) { unsigned v; sscanf(h + 2 * i, "%2x", &v); out[i] = (uint8_t)v; }
    return (int)n;
}

static void hexs(const uint8_t *d, char *o) { hex_encode(d, 32, o); }

int main(void)
{
    uint8_t d[32];
    char h[65];
    sha256("abc", 3, d); hexs(d, h);
    CHECK(!strcmp(h, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    sha256("", 0, d); hexs(d, h);
    CHECK(!strcmp(h, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    const char *m2 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha256(m2, strlen(m2), d); hexs(d, h);
    CHECK(!strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    /* one million 'a', fed in odd pieces */
    sha256_t c;
    sha256_init(&c);
    char piece[997];
    memset(piece, 'a', sizeof piece);
    size_t left = 1000000;
    while (left) { size_t n = left < sizeof piece ? left : sizeof piece; sha256_update(&c, piece, n); left -= n; }
    sha256_final(&c, d); hexs(d, h);
    CHECK(!strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));

    /* RFC 4231 */
    uint8_t key[200], msg[200];
    char hm[65];
    memset(key, 0x0b, 20);
    hmac_sha256(key, 20, "Hi There", 8, d); hexs(d, hm);
    CHECK(!strcmp(hm, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
    hmac_sha256("Jefe", 4, "what do ya want for nothing?", 28, d); hexs(d, hm);
    CHECK(!strcmp(hm, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
    memset(key, 0xaa, 20); memset(msg, 0xdd, 50);
    hmac_sha256(key, 20, msg, 50, d); hexs(d, hm);
    CHECK(!strcmp(hm, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"));
    memset(key, 0xaa, 131);   /* key longer than the block */
    hmac_sha256(key, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 54, d); hexs(d, hm);
    CHECK(!strcmp(hm, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
    const char *t7 = "This is a test using a larger than block-size key and a larger than block-size data. The key needs to be hashed before being used by the HMAC algorithm.";
    hmac_sha256(key, 131, t7, strlen(t7), d); hexs(d, hm);
    CHECK(!strcmp(hm, "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"));

    /* Python reference values */
    uint8_t buf[2048], k2[256], mm[2048];
    int bad = 0;
    for (size_t i = 0; i < sizeof PY_SHA / sizeof *PY_SHA; i++) {
        int n = unhex(PY_SHA[i].msg, buf, sizeof buf);
        sha256(buf, (size_t)n, d); hexs(d, h);
        if (strcmp(h, PY_SHA[i].digest)) bad++;
        /* the same in one-byte updates */
        sha256_init(&c);
        for (int j = 0; j < n; j++) sha256_update(&c, buf + j, 1);
        sha256_final(&c, d); hexs(d, h);
        if (strcmp(h, PY_SHA[i].digest)) bad++;
    }
    CHECK(bad == 0);
    for (size_t i = 0; i < sizeof PY_HMAC / sizeof *PY_HMAC; i++) {
        int kl = unhex(PY_HMAC[i].key, k2, sizeof k2), ml = unhex(PY_HMAC[i].msg, mm, sizeof mm);
        hmac_sha256(k2, (size_t)kl, mm, (size_t)ml, d); hexs(d, h);
        if (strcmp(h, PY_HMAC[i].mac)) bad++;
    }
    CHECK(bad == 0);

    /* helpers */
    CHECK(ct_equal("abcd", "abcd", 4) && !ct_equal("abcd", "abce", 4) && !ct_equal("abcd", "bbcd", 4) && ct_equal("x", "y", 0));
    char hx[9];
    hex_encode((const uint8_t *)"\x00\x0f\xa5\xff", 4, hx);
    CHECK(!strcmp(hx, "000fa5ff"));
    return CHECK_DONE();
}
