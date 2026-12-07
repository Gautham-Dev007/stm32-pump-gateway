#include "log.h"

#include <stdarg.h>
#include <stdio.h>

#include "board.h"
#include "uart_io.h"

static log_level_t level = LOG_INF;
static uint32_t dropped;

void log_set_level(log_level_t lvl) { level = lvl; }
log_level_t log_get_level(void) { return level; }
uint32_t log_dropped(void) { return dropped; }

void log_msg(log_level_t lvl, const char *tag, const char *fmt, ...)
{
    static const char letter[] = { 'E', 'W', 'I', 'D' };
    if (lvl > level) {
        return;
    }
    char buf[192];
    uint32_t t = HAL_GetTick();
    int n = snprintf(buf, sizeof buf, "[%6lu.%03lu] %c %s: ", (unsigned long)(t / 1000u),
                     (unsigned long)(t % 1000u), letter[lvl], tag);
    if (n < 0) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(buf + n, sizeof buf - (size_t)n - 2u, fmt, ap);
    va_end(ap);
    if (m < 0) {
        return;
    }
    size_t len = (size_t)n + (size_t)m;
    if (len > sizeof buf - 3u) {
        len = sizeof buf - 3u;  /* truncated message */
    }
    buf[len++] = '\r';
    buf[len++] = '\n';
    if (uio_write(UIO_DEBUG, buf, len) < len) {
        dropped++;
    }
}
