#ifndef SIMPROF_H
#define SIMPROF_H

#include <stdbool.h>
#include <stdint.h>

#include "config.h"

typedef struct {
    bool iot;            /* IoT profile */
    bool sms;            /* SMS may be used */
    bool voice;          /* voice calls (IVRS) may be used */
    bool compact;        /* compact telemetry */
    uint16_t keepalive;  /* MQTT keep-alive, s */
    bool known;          /* false until the SIM identity is known (ICCID read) and no override is set */
    const char *why;     /* how the profile was chosen */
} simprof_t;

/* Resolves the profile from the settings and the SIM identity (either text may be empty). */
void simprof_resolve(const cfg_t *c, const char *iccid, const char *imsi, simprof_t *out);

bool simprof_host_allowed(const simprof_t *p, const cfg_t *c, const char *host);

#endif
