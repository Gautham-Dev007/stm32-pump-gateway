#ifndef MODBUS_MAP_H
#define MODBUS_MAP_H

#include <stdint.h>

#include "modbus.h"
#include "motor.h"

typedef struct {
    int32_t vll_mv[3], vph_mv[3], i_ma[3];
    uint32_t freq_mhz;
    int32_t ain_mv[3], vbat_mv, vin_mv;
    motor_status_t motor;
    uint32_t uptime_s;
    uint32_t now_ms;           /* time base for motor commands */
} mbmap_inputs_t;

extern const mb_map_t mbmap;
void mbmap_update(const mbmap_inputs_t *in);

#define MBMAP_N_INPUT    23u
#define MBMAP_N_HOLDING  13u
#define MBMAP_N_COILS    3u
#define MBMAP_N_DISCRETE 7u

#endif
