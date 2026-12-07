#ifndef APP_EEPROM_H
#define APP_EEPROM_H
#include <stdint.h>

#define EE_SIZE      8192u
#define EE_PAGE_SIZE 32u

typedef enum {
    EE_OK = 0,
    EE_ERR_BUS = -1,      /* I2C transfer failed (NACK, bus error) */
    EE_ERR_TIMEOUT = -2,  /* write cycle did not finish (device kept NACKing) */
    EE_ERR_VERIFY = -3,   /* read-back differs: write protected or faulty */
    EE_ERR_RANGE = -4,    /* address range outside the device */
} ee_status_t;

typedef struct {
    int (*page_write)(uint16_t addr, const uint8_t *data, uint16_t len); /* within one page; 0 = ok */
    int (*read)(uint16_t addr, uint8_t *data, uint16_t len);             /* 0 = ok */
    void (*set_wp)(int protect);                                         /* 1 = protected (WP high) */
    int (*wait_ready)(void);                                             /* ACK poll; 0 = ready */
} ee_bus_t;

typedef struct {
    uint32_t page_writes;
    uint32_t bus_errors;
    uint32_t timeouts;
    uint32_t verify_errors;
} ee_stats_t;

void ee_init(const ee_bus_t *bus);
ee_status_t ee_read(uint16_t addr, void *buf, uint16_t len);
ee_status_t ee_write(uint16_t addr, const void *buf, uint16_t len);

ee_status_t ee_write_protected_test(uint16_t addr, const void *buf, uint16_t len);
const ee_stats_t *ee_get_stats(void);
const char *ee_status_str(ee_status_t s);

#endif
