#ifndef RCMD_H
#define RCMD_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    int (*exec)(const char *line, char *out, size_t outlen, void *ctx);   /* runs one console line, captures its output; 0 = done */
    size_t (*status)(char *out, size_t outlen, void *ctx);                /* one-line status for STATUS */
    void *ctx;
    bool local;     /* the sender is in radio range of the board: admin numbers and the broker may be set, secrets may not */
} rcmd_env_t;

typedef enum { RC_DONE = 0, RC_REFUSED, RC_BAD } rcmd_result_t;

rcmd_result_t rcmd_run(const rcmd_env_t *env, const char *text, char *reply, size_t n);
/* Settings that cannot be changed from outside: PIN, admin numbers, everything under mqtt. */
bool rcmd_key_forbidden(const char *key);
/* For a local sender (BLE): only the secrets stay on the console: PIN, broker key and password, the broker whitelist. */
bool rcmd_key_forbidden_local(const char *key);

#endif
