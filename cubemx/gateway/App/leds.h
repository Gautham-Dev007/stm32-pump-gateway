#ifndef LEDS_H
#define LEDS_H

typedef enum { LED_ID_PWR = 0, LED_ID_NET, LED_ID_FAULT, LED_ID_COUNT } led_id_t;
typedef enum { LED_OFF = 0, LED_ON, LED_SLOW, LED_FAST, LED_BLIP } led_pattern_t;

void leds_init(void);
void leds_set(led_id_t id, led_pattern_t p);
led_pattern_t leds_get(led_id_t id);
void leds_task(void);              /* call every 50 ms */
const char *leds_pattern_name(led_pattern_t p);
int leds_parse_id(const char *s);  /* -1 if unknown */
int leds_parse_pattern(const char *s);

#endif
