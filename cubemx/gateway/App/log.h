#ifndef LOG_H
#define LOG_H

#include <stdint.h>

typedef enum { LOG_ERR = 0, LOG_WRN, LOG_INF, LOG_DBG } log_level_t;

void log_set_level(log_level_t lvl);
log_level_t log_get_level(void);
void log_msg(log_level_t lvl, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
uint32_t log_dropped(void);

#define LOGE(tag, ...) log_msg(LOG_ERR, tag, __VA_ARGS__)
#define LOGW(tag, ...) log_msg(LOG_WRN, tag, __VA_ARGS__)
#define LOGI(tag, ...) log_msg(LOG_INF, tag, __VA_ARGS__)
#define LOGD(tag, ...) log_msg(LOG_DBG, tag, __VA_ARGS__)

#endif
