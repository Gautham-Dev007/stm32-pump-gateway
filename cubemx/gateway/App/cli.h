#ifndef CLI_H
#define CLI_H

#include <stddef.h>

#define CLI_LINE_MAX 96
#define CLI_MAX_ARGS 8

#define CLI_USAGE  (-1)
#define CLI_FAILED 1
typedef int (*cli_fn_t)(int argc, char **argv);
typedef void (*cli_out_t)(const char *s, size_t len);

typedef struct {
    const char *name;
    const char *usage;   /* arguments, e.g. "<pwr|net|fault> <off|on|slow|fast>" */
    const char *help;
    cli_fn_t fn;
} cli_cmd_t;

void cli_init(const cli_cmd_t *cmds, size_t count, cli_out_t out, const char *prompt);
void cli_feed(char c);
int cli_exec_line(char *line);       /* run one line directly (used by tests and SMS later) */
void cli_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void cli_print_help(void);

void cli_capture_begin(char *buf, size_t max);
size_t cli_capture_end(void);

#endif
