#include <string.h>
#include "check.h"
#include "cli.h"

static char out[4096];
static size_t out_len;
static void sink(const char *s, size_t len)
{
    if (out_len + len < sizeof out) { memcpy(out + out_len, s, len); out_len += len; out[out_len] = 0; }
}
static void reset_out(void) { out_len = 0; out[0] = 0; }

static int calls, last_argc;
static char last_argv[CLI_MAX_ARGS][CLI_LINE_MAX + 1];
static int cmd_echo(int argc, char **argv)
{
    calls++; last_argc = argc;
    for (int i = 0; i < argc; i++) strcpy(last_argv[i], argv[i]);
    return 0;
}
static int cmd_fail(int argc, char **argv) { (void)argc; (void)argv; return CLI_USAGE; }
static int cmd_err(int argc, char **argv) { (void)argc; (void)argv; cli_printf("error: x\r\n"); return CLI_FAILED; }

static const cli_cmd_t cmds[] = {
    { "echo", "[args]", "echo args", cmd_echo },
    { "fail", "<x>", "always fails", cmd_fail },
    { "err", "<y>", "reports its own error", cmd_err },
};

static int count(const char *hay, const char *needle)
{
    int n = 0;
    for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle)) n++;
    return n;
}

static void feed(const char *s) { while (*s) cli_feed(*s++); }

int main(void)
{
    cli_init(cmds, sizeof cmds / sizeof cmds[0], sink, "> ");

    /* simple command with arguments, CR ending, echo of typed characters */
    reset_out(); calls = 0;
    feed("echo a bb  ccc\r");
    CHECK(calls == 1 && last_argc == 4);
    CHECK(strcmp(last_argv[1], "a") == 0 && strcmp(last_argv[3], "ccc") == 0);
    CHECK(strstr(out, "echo a bb  ccc") != NULL);  /* echoed */
    CHECK(strstr(out, "> ") != NULL);              /* prompt after the line */

    calls = 0; reset_out();
    feed("echo x\r\n");
    CHECK(calls == 1);
    CHECK(count(out, "> ") == 1);
    feed("echo y\n\r");
    CHECK(calls == 2);

    /* backspace and DEL edit the line */
    calls = 0;
    feed("ecXo\b\bho z\x7f" "q\r");
    CHECK(calls == 1 && strcmp(last_argv[0], "echo") == 0 && strcmp(last_argv[1], "q") == 0);

    /* unknown command */
    reset_out();
    feed("nope\r");
    CHECK(strstr(out, "unknown command 'nope'") != NULL);

    /* failing command prints its usage */
    reset_out();
    feed("fail\r");
    CHECK(strstr(out, "usage: fail <x>") != NULL);

    /* a command that reported its own error: no usage line */
    reset_out();
    feed("err\r");
    CHECK(strstr(out, "error: x") != NULL && strstr(out, "usage") == NULL);

    /* too many arguments is an error, the command is not run */
    reset_out(); calls = 0;
    feed("echo 1 2 3 4 5 6 7 8\r");
    CHECK(calls == 0 && strstr(out, "too many arguments") != NULL);
    feed("echo 1 2 3 4 5 6 7\r");
    CHECK(calls == 1 && last_argc == 8);

    /* an overlong line is rejected, not truncated into a command */
    reset_out(); calls = 0;
    for (int i = 0; i < CLI_LINE_MAX + 20; i++) cli_feed(i < 5 ? "echo "[i] : 'x');
    cli_feed('\r');
    CHECK(calls == 0 && strstr(out, "line too long") != NULL);
    feed("echo ok\r");   /* and the CLI recovers */
    CHECK(calls == 1);

    /* control characters are ignored; empty lines do nothing */
    calls = 0;
    feed("\x01\x1b" "echo\r\r\r");
    CHECK(calls == 1);

    /* help lists every command */
    reset_out();
    cli_print_help();
    CHECK(strstr(out, "echo") && strstr(out, "fail"));

    return CHECK_DONE();
}
