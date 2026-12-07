#include "check.h"
#include "fake_eeprom.h"

static uint8_t pattern(int i) { return (uint8_t)(i * 7 + 3); }

int main(void)
{
    uint8_t buf[200], back[200];
    for (int i = 0; i < 200; i++) buf[i] = pattern(i);

    /* Write crossing several page boundaries, starting mid-page. */
    fe_reset();
    CHECK(ee_write(30, buf, 70) == EE_OK);       /* pages: 30-31 | 32-63 | 64-95 | 96-99 */
    CHECK(fe_pages == 4);
    CHECK(ee_read(30, back, 70) == EE_OK);
    CHECK(memcmp(buf, back, 70) == 0);
    CHECK(fe_mem[29] == 0xFF && fe_mem[100] == 0xFF);   /* neighbours untouched */
    CHECK(fe_wp == 1);                           /* write protect re-asserted */
    CHECK(fe_wp_low_events == 1);

    /* Exactly one aligned page, and a single byte at the last address. */
    fe_reset();
    CHECK(ee_write(64, buf, 32) == EE_OK && fe_pages == 1);
    CHECK(ee_write(EE_SIZE - 1, buf, 1) == EE_OK && fe_mem[EE_SIZE - 1] == buf[0]);

    /* Range checks. */
    CHECK(ee_write(EE_SIZE - 1, buf, 2) == EE_ERR_RANGE);
    CHECK(ee_read(EE_SIZE, back, 1) == EE_ERR_RANGE);
    CHECK(ee_write(0, buf, 0) == EE_OK);

    /* Write protection: with WP held high nothing changes and verify reports it. */
    fe_reset();
    CHECK(ee_write_protected_test(0, buf, 10) == EE_ERR_VERIFY);
    CHECK(fe_mem[0] == 0xFF && fe_rejected == 1 && fe_wp == 1);
    CHECK(ee_get_stats()->verify_errors == 1);

    /* A WP line stuck high (hardware fault) is detected by ee_write, and WP ends asserted. */
    fe_reset();
    fe_stuck_wp = 1;
    CHECK(ee_write(0, buf, 40) == EE_ERR_VERIFY);
    CHECK(fe_wp == 1);

    /* Power loss: the second page is lost; verify catches it at once. */
    fe_reset();
    fe_power_fail_after = 1;
    CHECK(ee_write(0, buf, 64) == EE_ERR_VERIFY);
    CHECK(fe_wp == 1);
    return CHECK_DONE();
}
