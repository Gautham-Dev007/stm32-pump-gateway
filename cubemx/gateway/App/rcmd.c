#include "rcmd.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool upper_eq(const char *w, const char *kw)
{
    for (; *w && *kw; w++, kw++) if (toupper((unsigned char)*w) != *kw) return false;
    return *w == '\0' && *kw == '\0';
}

bool rcmd_key_forbidden(const char *key)
{
    /* access control and the way out to the broker are changed on the console only */
    return strcmp(key, "sms.pin") == 0 || strncmp(key, "admin", 5) == 0 || strncmp(key, "mqtt.", 5) == 0 || strcmp(key, "sim.whitelist") == 0;
}

bool rcmd_key_forbidden_local(const char *key)
{
    return strcmp(key, "sms.pin") == 0 || strcmp(key, "mqtt.key") == 0 || strcmp(key, "mqtt.pass") == 0 || strcmp(key, "sim.whitelist") == 0;
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == '\t')) s[--n] = '\0';
}

static rcmd_result_t run_line(const rcmd_env_t *env, const char *line, char *reply, size_t n)
{
    char cmd[160], out[160];
    snprintf(cmd, sizeof cmd, "%s", line);
    out[0] = '\0';
    int rc = env->exec(cmd, out, sizeof out, env->ctx);
    trim(out);
    for (char *p = out; *p; p++) if (*p == '\n') *p = ';';
    if (rc == 0) {
        snprintf(reply, n, "OK%s%s", out[0] ? ": " : "", out);
        return RC_DONE;
    }
    snprintf(reply, n, "ERR %s", out[0] ? out : "failed");
    return RC_REFUSED;
}

rcmd_result_t rcmd_run(const rcmd_env_t *env, const char *text, char *reply, size_t n)
{
    while (*text == ' ' || *text == '\t') text++;
    char word[16];
    size_t k = 0;
    while (text[k] && text[k] != ' ' && text[k] != '\t' && k + 1u < sizeof word) { word[k] = text[k]; k++; }
    word[k] = '\0';
    const char *arg = text + k;
    while (*arg && *arg != ' ' && *arg != '\t') arg++;   /* a word longer than the buffer cannot match anyway */
    while (*arg == ' ' || *arg == '\t') arg++;
    char line[160];

    if (upper_eq(word, "STATUS")) {
        reply[0] = '\0';
        if (env->status) env->status(reply, n, env->ctx);
        if (!reply[0]) snprintf(reply, n, "no status");
        return RC_DONE;
    }
    if (upper_eq(word, "START")) return run_line(env, "motor start", reply, n);
    if (upper_eq(word, "STOP")) return run_line(env, "motor stop", reply, n);
    if (upper_eq(word, "RESET")) return run_line(env, "motor reset", reply, n);
    if (upper_eq(word, "SAVE")) return run_line(env, "config save", reply, n);
    if (upper_eq(word, "SET") || upper_eq(word, "GET")) {
        bool set = upper_eq(word, "SET");
        char key[40];
        size_t j = 0;
        while (arg[j] && arg[j] != ' ' && j + 1u < sizeof key) { key[j] = arg[j]; j++; }
        key[j] = '\0';
        if (!key[0]) { snprintf(reply, n, set ? "ERR usage: SET key value" : "ERR usage: GET key"); return RC_BAD; }
        if (set && (env->local ? rcmd_key_forbidden_local(key) : rcmd_key_forbidden(key))) { snprintf(reply, n, "ERR not allowed by remote command"); return RC_REFUSED; }
        snprintf(line, sizeof line, "config %s %s", set ? "set" : "get", arg);
        return run_line(env, line, reply, n);
    }
    if (upper_eq(word, "CAL")) {
        snprintf(line, sizeof line, "cal %s", arg);
        return run_line(env, line, reply, n);
    }
    if (upper_eq(word, "LORA")) {
        snprintf(line, sizeof line, "lora send %s", arg);
        return run_line(env, line, reply, n);
    }
    if (upper_eq(word, "HELP")) { snprintf(reply, n, "STATUS START STOP RESET SET k v GET k CAL ... SAVE LORA n text"); return RC_DONE; }
    snprintf(reply, n, "ERR unknown command (HELP)");
    return RC_BAD;
}
