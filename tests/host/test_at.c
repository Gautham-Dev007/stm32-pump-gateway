#include <stdio.h>
#include <string.h>

#include "at.h"
#include "check.h"

static char tx[1024];
static size_t tx_len;
static size_t wr(const void *d, size_t n, void *c) { (void)c; memcpy(tx + tx_len, d, n); tx_len += n; tx[tx_len] = 0; return n; }

static at_t at;
static struct { int n; at_result_t res; int code; char rsp[AT_RSP_MAX]; uint32_t elapsed; } done[8];
static int ndone;
static char urc_line[8][AT_LINE_MAX];
static int nurc;

static void on_done(const at_done_t *d, void *ctx)
{
    (void)ctx;
    done[ndone].n = ndone;
    done[ndone].res = d->result;
    done[ndone].code = d->code;
    snprintf(done[ndone].rsp, sizeof done[ndone].rsp, "%s", d->rsp);
    done[ndone].elapsed = d->elapsed_ms;
    ndone++;
}
static void on_urc(const char *l, void *ctx) { (void)ctx; snprintf(urc_line[nurc++ & 7], AT_LINE_MAX, "%s", l); }

static void reset(void)
{
    at_init(&at, wr, NULL);
    at_add_urc(&at, "+CMTI:", on_urc, NULL);
    at_add_urc(&at, "RDY", on_urc, NULL);
    at_add_urc(&at, "+CEREG:", on_urc, NULL);
    tx_len = 0; tx[0] = 0; ndone = 0; nurc = 0;
    memset(done, 0, sizeof done);
}
static void rx(const char *s, uint32_t t) { for (; *s; s++) at_rx(&at, (uint8_t)*s, t); }
static void cmd(const char *c, uint32_t to, const char *prefix)
{
    at_cmd_t x = { .cmd = c, .timeout_ms = to, .rsp_prefix = prefix, .done = on_done };
    CHECK(at_submit(&at, &x) == 0);
}

int main(void)
{
    /* simple command: sent with CR, OK ends it, response lines collected */
    reset();
    cmd("AT+CSQ", 1000, NULL);
    CHECK(tx_len == 0);                       /* nothing is sent before the first poll */
    at_poll(&at, 100);
    CHECK(strcmp(tx, "AT+CSQ\r") == 0);
    rx("\r\n+CSQ: 23,99\r\n\r\nOK\r\n", 150);
    CHECK(ndone == 1 && done[0].res == AT_OK && strcmp(done[0].rsp, "+CSQ: 23,99") == 0 && done[0].elapsed == 50);
    CHECK(!at_busy(&at));

    /* echo is ignored, also when ATE0 was never sent */
    reset();
    cmd("AT+GSN", 500, NULL);
    at_poll(&at, 0);
    rx("AT+GSN\r\r\n866000000000017\r\n\r\nOK\r\n", 10);
    CHECK(ndone == 1 && strcmp(done[0].rsp, "866000000000017") == 0);

    /* errors */
    reset();
    cmd("AT+CPIN?", 500, NULL); cmd("AT+X", 500, NULL); cmd("AT+CMGS=1", 500, NULL); cmd("AT+Y", 500, NULL);
    at_poll(&at, 0);  rx("\r\n+CME ERROR: 10\r\n", 5);
    at_poll(&at, 5);  rx("\r\nERROR\r\n", 6);
    at_poll(&at, 6);  rx("\r\n+CMS ERROR: 304\r\n", 7);
    at_poll(&at, 7);  rx("\r\nOK\r\n", 8);
    CHECK(ndone == 4);
    CHECK(done[0].res == AT_CME_ERROR && done[0].code == 10);
    CHECK(done[1].res == AT_ERROR);
    CHECK(done[2].res == AT_CMS_ERROR && done[2].code == 304);
    CHECK(done[3].res == AT_OK);
    CHECK(at.stats.cmds == 4 && at.stats.ok == 1 && at.stats.errors == 3);

    /* commands run strictly one after the other */
    reset();
    cmd("AT+A", 500, NULL); cmd("AT+B", 500, NULL);
    at_poll(&at, 0); at_poll(&at, 1); at_poll(&at, 2);
    CHECK(strcmp(tx, "AT+A\r") == 0);
    rx("\r\nOK\r\n", 3);
    at_poll(&at, 3);
    CHECK(strcmp(tx, "AT+A\rAT+B\r") == 0);

    /* timeout, then the next command still works; a late answer to the first is not taken for the second */
    reset();
    cmd("AT+A", 500, NULL); cmd("AT+B", 500, NULL);
    at_poll(&at, 0);
    at_poll(&at, 499); CHECK(ndone == 0);
    at_poll(&at, 500); CHECK(ndone == 1 && done[0].res == AT_TIMEOUT && at.stats.timeouts == 1);
    at_poll(&at, 501);
    CHECK(strcmp(tx, "AT+A\rAT+B\r") == 0);
    rx("\r\nOK\r\n", 600);
    CHECK(ndone == 2 && done[1].res == AT_OK);   /* documented limitation: a late OK of A would end B; the modem layer waits before the next command */

    /* timing across a wrapping millisecond counter */
    reset();
    cmd("AT", 100, NULL);
    at_poll(&at, 0xFFFFFFF0u);
    at_poll(&at, 0x00000040u);   /* 80 ms later */
    CHECK(ndone == 0);
    at_poll(&at, 0x00000054u);   /* 100 ms */
    CHECK(ndone == 1 && done[0].res == AT_TIMEOUT);

    /* URCs: when idle, and by prefix while a command is running */
    reset();
    rx("\r\n+CMTI: \"SM\",3\r\n", 1);
    CHECK(nurc == 1 && strcmp(urc_line[0], "+CMTI: \"SM\",3") == 0);
    rx("\r\nSOMETHING ELSE\r\n", 2);
    CHECK(nurc == 1 && at.stats.unknown_lines == 1);
    cmd("AT+CSQ", 500, NULL);
    at_poll(&at, 10);
    rx("\r\n+CMTI: \"SM\",4\r\n\r\n+CSQ: 20,99\r\n\r\nOK\r\n", 20);
    CHECK(nurc == 2 && strcmp(done[0].rsp, "+CSQ: 20,99") == 0);

    /* a response that looks like a URC: the command's response prefix wins */
    reset();
    cmd("AT+CEREG?", 500, "+CEREG:");
    at_poll(&at, 0);
    rx("\r\n+CEREG: 0,1\r\n\r\nOK\r\n", 5);
    CHECK(nurc == 0 && strcmp(done[0].rsp, "+CEREG: 0,1") == 0);
    cmd("AT+CEREG=2", 500, NULL);
    at_poll(&at, 6);
    rx("\r\n+CEREG: 5\r\n\r\nOK\r\n", 8);   /* without the prefix it is a URC */
    CHECK(nurc == 1 && done[1].rsp[0] == '\0');

    /* byte-by-byte arrival and a bare LF / CR mix */
    reset();
    cmd("AT+QCCID", 500, NULL);
    at_poll(&at, 0);
    const char *s = "\r\n+QCCID: 8991\r\n\r\nOK\r\n";
    for (const char *p = s; *p; p++) at_rx(&at, (uint8_t)*p, 1);
    CHECK(done[0].res == AT_OK && strcmp(done[0].rsp, "+QCCID: 8991") == 0);

    /* data prompt */
    reset();
    at_cmd_t pc = { .cmd = "AT+CMGS=\"+911234\"", .timeout_ms = 5000, .data = "hello\x1A", .data_len = 6, .final_ok = NULL, .done = on_done };
    CHECK(at_submit(&at, &pc) == 0);
    at_poll(&at, 0);
    size_t before = tx_len;
    rx("\r\n>", 1);
    CHECK(tx_len == before);                  /* no data before the space */
    rx(" ", 2);
    CHECK(tx_len == before + 6 && memcmp(tx + before, "hello\x1A", 6) == 0);
    rx("\r\n+CMGS: 12\r\n\r\nOK\r\n", 3000);
    CHECK(done[0].res == AT_OK && strcmp(done[0].rsp, "+CMGS: 12") == 0);
    /* the MQTT prompt: ">" alone is enough (prompt_gt); a space after it is not part of the answer */
    reset();
    at_cmd_t gc = { .cmd = "AT+QMTPUBEX=0,1,1,0,\"t\",5", .timeout_ms = 5000, .data = "hello", .data_len = 5, .prompt_gt = true, .done = on_done };
    CHECK(at_submit(&at, &gc) == 0);
    at_poll(&at, 0);
    before = tx_len;
    rx("\r\n>", 1);
    CHECK(tx_len == before + 5 && memcmp(tx + before, "hello", 5) == 0);
    rx(" \r\nOK\r\n", 2);
    CHECK(done[0].res == AT_OK && done[0].rsp[0] == 0);
    /* the same with the space arriving first as part of "> " */
    reset();
    CHECK(at_submit(&at, &gc) == 0);
    at_poll(&at, 0);
    before = tx_len;
    rx("\r\n> ", 1);
    CHECK(tx_len == before + 5);
    rx("\r\nOK\r\n", 2);
    CHECK(done[0].res == AT_OK);
    /* without prompt_gt a lone ">" is not a prompt (SMS commands wait for "> ") */
    reset();
    at_submit(&at, &pc);
    at_poll(&at, 0);
    before = tx_len;
    rx("\r\n>", 1);
    CHECK(tx_len == before);
    /* data of up to AT_DATA_MAX bytes is accepted, one more is refused */
    reset();
    static char bigdata[AT_DATA_MAX + 1];
    memset(bigdata, 'a', sizeof bigdata);
    at_cmd_t dc = { .cmd = "AT+X", .data = bigdata, .data_len = AT_DATA_MAX, .done = on_done };
    CHECK(at_submit(&at, &dc) == 0);
    dc.data_len = AT_DATA_MAX + 1;
    CHECK(at_submit(&at, &dc) == -1);

    /* the prompt is only honoured for commands that carry data */
    reset();
    cmd("AT+X", 500, NULL);
    at_poll(&at, 0);
    before = tx_len;
    rx("> ", 1);
    CHECK(tx_len == before);

    /* alternative final result ("SEND OK") */
    reset();
    at_cmd_t fc = { .cmd = "AT+QISEND=0,2", .timeout_ms = 500, .final_ok = "SEND OK", .done = on_done };
    at_submit(&at, &fc);
    at_poll(&at, 0);
    rx("\r\nSEND OK\r\n", 4);
    CHECK(done[0].res == AT_OK);

    /* a line that ends the command as a failure ("NO CARRIER" for ATA); another command is not affected by it */
    reset();
    at_cmd_t ec = { .cmd = "ATA", .timeout_ms = 90000, .final_err = "NO CARRIER", .done = on_done };
    at_submit(&at, &ec);
    at_poll(&at, 0);
    rx("\r\nNO CARRIER\r\n", 4);
    CHECK(ndone == 1 && done[0].res == AT_ERROR);
    reset();
    cmd("AT+X", 500, NULL);
    at_poll(&at, 0);
    rx("\r\nNO CARRIER\r\nOK\r\n", 4);
    CHECK(ndone == 1 && done[0].res == AT_OK);

    /* queue limit, bad arguments */
    reset();
    for (int i = 0; i < AT_QUEUE; i++) cmd("AT", 100, NULL);
    at_cmd_t ex = { .cmd = "AT" };
    CHECK(at_submit(&at, &ex) == -1);
    CHECK(at_submit(&at, NULL) == -1);
    char big[AT_CMD_MAX + 20];
    memset(big, 'A', sizeof big - 1); big[sizeof big - 1] = 0;
    reset();
    at_cmd_t bc = { .cmd = big };
    CHECK(at_submit(&at, &bc) == -1);

    /* abort: in-flight and queued commands end with AT_ABORTED, nothing else is sent */
    reset();
    cmd("AT+A", 500, NULL); cmd("AT+B", 500, NULL);
    at_poll(&at, 0);
    at_abort_all(&at);
    CHECK(ndone == 2 && done[0].res == AT_ABORTED && done[1].res == AT_ABORTED && !at_busy(&at));
    at_poll(&at, 1);
    CHECK(strcmp(tx, "AT+A\r") == 0);

    /* a callback may submit the next command */
    reset();
    cmd("AT+A", 500, NULL);
    at_poll(&at, 0);
    rx("\r\nOK\r\n", 1);
    cmd("AT+B", 500, NULL);
    at_poll(&at, 2);
    CHECK(strcmp(tx, "AT+A\rAT+B\r") == 0);

    /* long lines are dropped, not truncated into something else; response overflow is counted */
    reset();
    cmd("AT+X", 5000, NULL);
    at_poll(&at, 0);
    char longline[AT_LINE_MAX + 40];
    memset(longline, 'x', sizeof longline - 1); longline[sizeof longline - 1] = 0;
    rx(longline, 1); rx("\r\n", 2);
    CHECK(at.stats.overflows == 1);
    rx("\r\nOK\r\n", 3);
    CHECK(done[0].res == AT_OK && done[0].rsp[0] == '\0');
    reset();
    cmd("AT+X", 5000, NULL);
    at_poll(&at, 0);
    for (int i = 0; i < 20; i++) rx("\r\n+LINE: 0123456789012345678901234567890123456789\r\n", 1);
    rx("\r\nOK\r\n", 3);
    CHECK(at.stats.overflows >= 1 && done[0].res == AT_OK && strlen(done[0].rsp) < AT_RSP_MAX);

    /* line length limit: AT_LINE_MAX - 1 characters fit, one more and the line is dropped */
    reset();
    char edge[AT_LINE_MAX + 2];
    memset(edge, 'x', sizeof edge); memcpy(edge, "RDY", 3);
    edge[AT_LINE_MAX - 1] = 0;
    rx(edge, 1); rx("\r\n", 2);
    CHECK(nurc == 1 && strlen(urc_line[0]) == AT_LINE_MAX - 1u && at.stats.overflows == 0);
    edge[AT_LINE_MAX - 1] = 'x'; edge[AT_LINE_MAX] = 0;
    rx(edge, 3); rx("\r\n", 4);
    CHECK(nurc == 1 && at.stats.overflows == 1);

    /* parsing helpers */
    int v[6];
    CHECK(at_parse_ints("+COPS: 0,0,\"TEST 5\",7", v, 6) == 3 && v[0] == 0 && v[2] == 7);   /* digits inside quotes are skipped */
    CHECK(at_parse_ints("+CSQ: 23,99", v, 6) == 2 && v[0] == 23 && v[1] == 99);
    CHECK(at_parse_ints("+X: -5,12", v, 6) == 2 && v[0] == -5);
    CHECK(at_parse_ints("+CSQ: 1,2,3,4,5,6,7,8", v, 3) == 3);
    char out[16];
    CHECK(at_get_string("+QIACT: 1,1,1,\"10.1.2.3\"", 0, out, sizeof out) && strcmp(out, "10.1.2.3") == 0);
    CHECK(at_get_string("+COPS: 0,0,\"AB\",7,\"CD\"", 1, out, sizeof out) && strcmp(out, "CD") == 0);
    CHECK(!at_get_string("+CSQ: 1,2", 0, out, sizeof out));
    CHECK(at_get_string("\"0123456789ABCDEFGHIJ\"", 0, out, 8) && strlen(out) == 7);
    const char *r = "+A: 1\n+B: 2\n+A: 3";
    CHECK(at_find_line(r, "+B:") == r + 6 && at_find_line(r, "+C:") == NULL && at_find_line(r, "+A:") == r);

    return CHECK_DONE();
}
