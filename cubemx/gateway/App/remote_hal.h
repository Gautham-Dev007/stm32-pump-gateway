#ifndef REMOTE_HAL_H
#define REMOTE_HAL_H

#include <stddef.h>

/* Runs one console line and puts what it printed into out (CR removed). 0 = the command succeeded. */
int remote_exec(const char *line, char *out, size_t n, void *ctx);
/* "RUNNING; V 415/415/415; I 10/10/10 A; th 41%; relays 100; CSQ 23" */
size_t remote_status(char *out, size_t n, void *ctx);

#endif
