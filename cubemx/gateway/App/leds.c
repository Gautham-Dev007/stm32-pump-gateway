#include "leds.h"

#include <string.h>

#include "board.h"

static const struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } hw[LED_ID_COUNT] = {
    [LED_ID_PWR]   = { LED_PWR_GPIO_Port, LED_PWR_Pin, "pwr" },
    [LED_ID_NET]   = { LED_NET_GPIO_Port, LED_NET_Pin, "net" },
    [LED_ID_FAULT] = { LED_FAULT_GPIO_Port, LED_FAULT_Pin, "fault" },
};
static const char *const pattern_names[] = { "off", "on", "slow", "fast", "blip" };
static led_pattern_t pattern[LED_ID_COUNT];
static uint32_t phase;  /* 50 ms steps, wraps every 1 s (20 steps) */

void leds_init(void)
{
    leds_set(LED_ID_PWR, LED_BLIP);
    leds_set(LED_ID_NET, LED_OFF);
    leds_set(LED_ID_FAULT, LED_OFF);
}

void leds_set(led_id_t id, led_pattern_t p) { pattern[id] = p; }
led_pattern_t leds_get(led_id_t id) { return pattern[id]; }
const char *leds_pattern_name(led_pattern_t p) { return pattern_names[p]; }

int leds_parse_id(const char *s)
{
    for (int i = 0; i < (int)LED_ID_COUNT; i++) {
        if (strcmp(s, hw[i].name) == 0) {
            return i;
        }
    }
    return -1;
}

int leds_parse_pattern(const char *s)
{
    for (int i = 0; i < (int)(sizeof pattern_names / sizeof pattern_names[0]); i++) {
        if (strcmp(s, pattern_names[i]) == 0) {
            return i;
        }
    }
    return -1;
}

void leds_task(void)
{
    phase = (phase + 1u) % 20u;
    for (int i = 0; i < (int)LED_ID_COUNT; i++) {
        int on;
        switch (pattern[i]) {
        case LED_ON:   on = 1; break;
        case LED_SLOW: on = phase < 10u; break;            /* 1 Hz, 50 % */
        case LED_FAST: on = (phase % 4u) < 2u; break;      /* 5 Hz */
        case LED_BLIP: on = phase < 2u; break;             /* 100 ms per second */
        default:       on = 0; break;
        }
        HAL_GPIO_WritePin(hw[i].port, hw[i].pin, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
    }
}
