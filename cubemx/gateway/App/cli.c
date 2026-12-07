#include "cli.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static const cli_cmd_t *table;
static size_t table_len;
static cli_out_t output;
static const char *prompt_str = "> ";
static char line[CLI_LINE_MAX + 1];
static size_t line_len;
static int overflow;
static char last_eol;

static char *cap_buf;
static size_t cap_len, cap_max;

static void emit(const char *s, size_t n)
{
    if (cap_buf) {
        for (size_t i = 0; i < n; i++) {
            if (s[i] != '\r' && cap_len + 1u < cap_max) cap_buf[cap_len++] = s[i];
        }
        cap_buf[cap_len] = '\0';
    } else if (output != NULL) {
        output(s, n);
    }
}

void cli_capture_begin(char *buf, size_t max)
{
    cap_buf = buf; cap_len = 0; cap_max = max;
    if (max) buf[0] = '\0';
}

size_t cli_capture_end(void)
{
    size_t n = cap_len;
    cap_buf = NULL; cap_len = cap_max = 0;
    return n;
}

static void out_str(const char *s)
{
    if (cap_buf || output != NULL) {
        emit(s, strlen(s));
    }
}

void cli_printf(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof buf) {
        n = (int)sizeof buf - 1;
    }
    emit(buf, (size_t)n);
}

void cli_init(const cli_cmd_t *cmds, size_t count, cli_out_t out, const char *prompt)
{
    table = cmds;
    table_len = count;
    output = out;
    if (prompt != NULL) {
        prompt_str = prompt;
    }
    line_len = 0;
    overflow = 0;
    last_eol = 0;
}

void cli_print_help(void)
{
    for (size_t i = 0; i < table_len; i++) {
        cli_printf("  %-8s %-28s %s\r\n", table[i].name, table[i].usage ? table[i].usage : "", table[i].help);
    }
}

int cli_exec_line(char *s)
{
    char *argv[CLI_MAX_ARGS];
    int argc = 0;
    char *save = NULL;
    for (char *tok = strtok_r(s, " \t", &save); tok != NULL; tok = strtok_r(NULL, " \t", &save)) {
        if (argc == CLI_MAX_ARGS) {
            cli_printf("error: too many arguments (max %d)\r\n", CLI_MAX_ARGS);
            return -1;
        }
        argv[argc++] = tok;
    }
    if (argc == 0) {
        return 0;
    }
    for (size_t i = 0; i < table_len; i++) {
        if (strcmp(argv[0], table[i].name) == 0) {
            int rc = table[i].fn(argc, argv);
            if (rc < 0) {
                cli_printf("usage: %s %s\r\n", table[i].name, table[i].usage ? table[i].usage : "");
            }
            return rc;
        }
    }
    cli_printf("error: unknown command '%s' (try 'help')\r\n", argv[0]);
    return -2;
}

void cli_feed(char c)
{
    if (c == '\r' || c == '\n') {
        /* Treat CRLF / LFCR as one line ending. */
        if (line_len == 0 && !overflow && last_eol != 0 && last_eol != c) {
            last_eol = 0;
            return;
        }
        last_eol = c;
        out_str("\r\n");
        if (overflow) {
            cli_printf("error: line too long (max %d characters)\r\n", CLI_LINE_MAX);
        } else {
            line[line_len] = '\0';
            (void)cli_exec_line(line);
        }
        line_len = 0;
        overflow = 0;
        out_str(prompt_str);
        return;
    }
    last_eol = 0;
    if (c == '\b' || c == 0x7F) {
        if (line_len > 0 && !overflow) {
            line_len--;
            out_str("\b \b");
        }
        return;
    }
    if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7E) {
        return;  /* ignore other control / non-ASCII bytes */
    }
    if (line_len >= CLI_LINE_MAX) {
        overflow = 1;
        return;
    }
    line[line_len++] = c;
    char echo[2] = { c, '\0' };
    out_str(echo);
}
