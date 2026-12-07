#include "board.h"
#include "eeprom.h"

#define EE_I2C_ADDR (0x50u << 1)
#define EE_XFER_TIMEOUT_MS 20u     /* 32 data bytes + 3 at 400 kHz take < 1 ms */
#define EE_WRITE_CYCLE_MS 10u      /* data sheet max tWR = 5 ms; double margin */

static int hal_page_write(uint16_t addr, const uint8_t *data, uint16_t len)
{
    return HAL_I2C_Mem_Write(&hi2c1, EE_I2C_ADDR, addr, I2C_MEMADD_SIZE_16BIT, (uint8_t *)data, len,
                             EE_XFER_TIMEOUT_MS) == HAL_OK ? 0 : -1;
}

static int hal_read(uint16_t addr, uint8_t *data, uint16_t len)
{
    uint32_t timeout = EE_XFER_TIMEOUT_MS + len / 32u;
    return HAL_I2C_Mem_Read(&hi2c1, EE_I2C_ADDR, addr, I2C_MEMADD_SIZE_16BIT, data, len, timeout) == HAL_OK
               ? 0 : -1;
}

static void hal_set_wp(int protect)
{
    HAL_GPIO_WritePin(EE_WP_GPIO_Port, EE_WP_Pin, protect ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

/* ACK polling: during its internal write cycle the device does not acknowledge its address. */
static int hal_wait_ready(void)
{
    uint32_t start = HAL_GetTick();
    do {
        if (HAL_I2C_IsDeviceReady(&hi2c1, EE_I2C_ADDR, 1, 2) == HAL_OK)
            return 0;
    } while (HAL_GetTick() - start < EE_WRITE_CYCLE_MS);
    return -1;
}

static const ee_bus_t hal_bus = {
    .page_write = hal_page_write,
    .read = hal_read,
    .set_wp = hal_set_wp,
    .wait_ready = hal_wait_ready,
};

void ee_hal_init(void)
{
    ee_init(&hal_bus);
}
