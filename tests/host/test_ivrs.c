#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "at.h"
#include "check.h"
#include "ivrs.h"

static at_t at;
static ivrs_t iv;
static uint32_t T;
static char admin[IVRS_ADMINS][16] = { "+919800000001", "+919800000002", "", "" };
static char pin[12] = "4821";
static bool enabled = true;

/* ---- fake module */
typedef struct { uint32_t due; char text[300]; } line_t;
static line_t outq[64];
static int nout;
static char cmdbuf[200];
static int cmdlen;
static char sent[64][200];
static int nsent;
static bool ata_ok, dtmf_ok, tts_silent, call_active;
static uint32_t tts_ms;
static char spoken[32][128];
static int nspoken;

static void schedule(uint32_t delay, const char *t)
{
    int k = 0;
    while (k < 64 && outq[k].due) k++;                 /* a free slot: one already delivered has due == 0 */
    if (k == 64) { fprintf(stderr, "fake module queue full\n"); exit(2); }
    outq[k].due = T + delay;
    snprintf(outq[k].text, sizeof outq[k].text, "\r\n%s\r\n", t);
    if (k >= nout) nout = k + 1;
}

static void module_cmd(const char *c)
{
    snprintf(sent[nsent++ % 64], sizeof sent[0], "%s", c);
    if (!strcmp(c, "AT+CLIP=1")) schedule(20, "OK");
    else if (!strcmp(c, "ATA")) { if (ata_ok) { call_active = true; schedule(100, "OK"); } else schedule(100, "NO CARRIER"); }
    else if (!strcmp(c, "AT+CHUP")) { call_active = false; schedule(50, "OK"); }
    else if (!strcmp(c, "AT+QTONEDET=1")) schedule(20, dtmf_ok ? "OK" : "ERROR");
    else if (!strncmp(c, "AT+QWTTS=1,0,2,\"", 16)) {
        if (!call_active) { schedule(20, "ERROR"); return; }
        const char *t = c + 16;
        size_t n = strlen(t);
        snprintf(spoken[nspoken++ % 32], sizeof spoken[0], "%.*s", (int)(n ? n - 1 : 0), t);
        schedule(20, "OK");
        if (!tts_silent) schedule(20 + tts_ms, "+QWTTS: 0");
    } else schedule(20, "ERROR");
}

static size_t wr(const void *d, size_t n, void *c)
{
    (void)c;
    for (size_t i = 0; i < n; i++) {
        char ch = ((const char *)d)[i];
        if (ch == '\r') { cmdbuf[cmdlen] = 0; if (cmdlen) module_cmd(cmdbuf); cmdlen = 0; }
        else if (cmdlen < (int)sizeof cmdbuf - 1) cmdbuf[cmdlen++] = ch;
    }
    return n;
}

static int nexec;
static char exec_log[16][64];
static int exec_fn(const char *line, char *out, size_t n, void *c) { (void)c; snprintf(exec_log[nexec++ % 16], 64, "%s", line); snprintf(out, n, "done"); return 0; }
static size_t status_fn(char *out, size_t n, void *c) { (void)c; return (size_t)snprintf(out, n, "RUNNING 8.0 A, v=415 \"x\"; ok"); }
static bool enabled_fn(void *c) { (void)c; return enabled; }

static void ring_cb(const char *l, void *c) { (void)l; ivrs_on_ring(c); }
static void clip_cb(const char *l, void *c) { ivrs_on_clip(c, l); }
static void nc_cb(const char *l, void *c) { (void)l; ivrs_on_no_carrier(c); }
static void dtmf_cb(const char *l, void *c) { ivrs_on_dtmf(c, l); }
static void tts_cb(const char *l, void *c) { ivrs_on_qwtts(c, l); }

static void fresh(void)
{
    memset(&at, 0, sizeof at);
    at_init(&at, wr, NULL);
    ivrs_init(&iv, &at, (const char (*)[16])admin, pin, enabled_fn, exec_fn, status_fn, NULL);
    at_add_urc(&at, "RING", ring_cb, &iv);
    at_add_urc(&at, "+CLIP:", clip_cb, &iv);
    at_add_urc(&at, "NO CARRIER", nc_cb, &iv);
    at_add_urc(&at, "+QTONEDET:", dtmf_cb, &iv);
    at_add_urc(&at, "+QWTTS:", tts_cb, &iv);
    nout = nsent = nspoken = nexec = cmdlen = 0;
    memset(outq, 0, sizeof outq);
    ata_ok = dtmf_ok = true; tts_silent = false; tts_ms = 500; call_active = false; enabled = true;
    strcpy(pin, "4821");
}

static void run_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i += 10) {
        T += 10;
        for (int k = 0; k < nout; k++) {
            if (outq[k].due && outq[k].due <= T) {
                for (char *p = outq[k].text; *p; p++) at_rx(&at, (uint8_t)*p, T);
                outq[k].due = 0;
            }
        }
        at_poll(&at, T);
        ivrs_poll(&iv, T);
    }
}

static void rx_line(const char *s) { char b[200]; snprintf(b, sizeof b, "\r\n%s\r\n", s); for (char *p = b; *p; p++) at_rx(&at, (uint8_t)*p, T); }
static void ring(const char *num)
{
    rx_line("RING");
    if (num) { char b[100]; snprintf(b, sizeof b, "+CLIP: \"%s\",145,,,\"\",0", num); rx_line(b); }
}
static void key(char c) { char b[40]; snprintf(b, sizeof b, "+QTONEDET: %c", c); rx_line(b); run_ms(100); }
static void keys(const char *s) { while (*s) key(*s++); }
static int count_sent(const char *c) { int n = 0; for (int i = 0; i < nsent && i < 64; i++) if (!strcmp(sent[i], c)) n++; return n; }
static bool said(const char *t) { for (int i = 0; i < nspoken && i < 32; i++) if (strstr(spoken[i], t)) return true; return false; }

/* a connected, authenticated call */
static void login(void)
{
    fresh();
    run_ms(500);
    ring("+919800000001");
    run_ms(1500);
    keys("4821#");
    run_ms(2000);
}

int main(void)
{
    /* ---- parser of the DTMF report (both forms taken from the manual's DTMF table) */
    char d = 0;
    CHECK(ivrs_parse_dtmf("+QTONEDET: 5", &d) && d == '5');
    CHECK(ivrs_parse_dtmf("+QTONEDET: 53", &d) && d == '5');
    CHECK(ivrs_parse_dtmf("+QTONEDET:#", &d) && d == '#' && ivrs_parse_dtmf("+QTONEDET: 35", &d) && d == '#');
    CHECK(ivrs_parse_dtmf("+QTONEDET: *", &d) && d == '*' && ivrs_parse_dtmf("+QTONEDET: 42", &d) && d == '*');
    CHECK(ivrs_parse_dtmf("+QTONEDET: d", &d) && d == 'D' && ivrs_parse_dtmf("+QTONEDET: 68", &d) && d == 'D' && ivrs_parse_dtmf("+QTONEDET: A", &d) && d == 'A');
    CHECK(ivrs_parse_dtmf("+QTONEDET: 48", &d) && d == '0' && ivrs_parse_dtmf("+QTONEDET: 57", &d) && d == '9');
    CHECK(!ivrs_parse_dtmf("+QTONEDET: 99", &d) && !ivrs_parse_dtmf("+QTONEDET: 47", &d) && !ivrs_parse_dtmf("+QTONEDET: 69", &d));
    CHECK(!ivrs_parse_dtmf("+QTONEDET: 58", &d) && !ivrs_parse_dtmf("+QTONEDET: 64", &d) && !ivrs_parse_dtmf("+QTONEDET: 41", &d) && !ivrs_parse_dtmf("+QTONEDET: 43", &d) && !ivrs_parse_dtmf("+QTONEDET: 36", &d) && !ivrs_parse_dtmf("+QTONEDET: 34", &d));
    CHECK(!ivrs_parse_dtmf("+QTONEDET: 1234", &d) && !ivrs_parse_dtmf("+QTONEDET: ", &d) && !ivrs_parse_dtmf("+QTONEDET: E", &d) && !ivrs_parse_dtmf("garbage", &d));
    CHECK(ivrs_pin_valid("1") && ivrs_pin_valid("12345678") && !ivrs_pin_valid("") && !ivrs_pin_valid("123456789") && !ivrs_pin_valid("12a4"));

    /* ---- setup */
    fresh();
    run_ms(300);
    CHECK(count_sent("AT+CLIP=1") == 1 && iv.state == 2);
    enabled = false; fresh(); enabled = false;
    run_ms(2000);
    CHECK(nsent == 0 && !strcmp(ivrs_state_str(&iv), "off"));          /* modem offline or voice off: nothing sent */
    ring("+919800000001"); run_ms(6000);
    CHECK(nsent == 0 && iv.st.calls == 0);
    fresh(); strcpy(pin, "12ab"); run_ms(2000);
    CHECK(nsent == 0);                                                  /* a PIN that cannot be keyed: voice off */

    /* ---- an admin calls: answer, PIN, menu */
    fresh();
    run_ms(500);
    ring("+919800000001");
    run_ms(300);
    CHECK(count_sent("ATA") == 1 && iv.state >= 4);
    run_ms(1500);
    CHECK(count_sent("AT+QTONEDET=1") == 1 && said("Enter your PIN, then hash"));
    ring("+919800000001"); ring("+919800000001");                       /* the network keeps ringing: no second call */
    run_ms(100);
    CHECK(count_sent("ATA") == 1 && iv.st.calls == 1);
    keys("4821#");
    run_ms(2000);
    CHECK(said("Welcome") && iv.authed && iv.st.wrong_pin == 0);
    key('1'); run_ms(1500);
    CHECK(nexec == 1 && !strcmp(exec_log[0], "motor start") && said("done") && iv.st.commands == 1);
    run_ms(3000);
    CHECK(said("Press 1 to start"));
    key('2'); run_ms(4000);
    CHECK(nexec == 2 && !strcmp(exec_log[1], "motor stop"));
    key('3'); run_ms(4000);
    CHECK(said("RUNNING 8.0 A"));
    CHECK(said("v 415 x ok"));                                          /* quotes and ';' never reach the AT line */
    for (int i = 0; i < nsent && i < 64; i++) if (!strncmp(sent[i], "AT+QWTTS", 8)) { int q = 0; for (char *p = sent[i]; *p; p++) q += *p == '"'; CHECK(q == 2); }
    key('7'); run_ms(4000);
    CHECK(said("Invalid choice") && nexec == 2);
    key('*'); run_ms(4000);
    CHECK(said("Goodbye") && count_sent("AT+CHUP") == 1 && iv.state == 2);

    /* ---- barge-in: keys pressed while the prompt is still being spoken count */
    fresh(); tts_ms = 6000; run_ms(500);
    ring("+919800000002"); run_ms(400);
    keys("4821#");
    run_ms(500);
    CHECK(iv.n_keys == 0 || iv.phase != 3);                             /* not lost */
    run_ms(15000);
    CHECK(iv.authed || said("Welcome"));

    /* ---- a stranger, a withheld number */
    fresh(); run_ms(500);
    ring("+919811111111"); run_ms(1000);
    CHECK(count_sent("ATA") == 0 && count_sent("AT+CHUP") == 1 && iv.st.rejected_caller == 1 && nspoken == 0);
    run_ms(3000);
    ring(NULL); run_ms(4300); run_ms(1500);
    CHECK(count_sent("ATA") == 0 && count_sent("AT+CHUP") == 2 && iv.st.rejected_caller == 2);
    run_ms(3000);
    ring("+9198000000010"); run_ms(1500);                               /* one digit more: not the admin */
    CHECK(count_sent("ATA") == 0 && iv.st.rejected_caller == 3);
    run_ms(3000);
    ring("919800000001"); run_ms(2000);                                  /* the admin without the plus sign: same subscriber */
    CHECK(count_sent("ATA") == 1);

    /* ---- wrong PINs: three tries, then the caller is locked for 15 minutes */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(2000);
    keys("1111#"); run_ms(2500);
    CHECK(iv.st.wrong_pin == 1 && said("Wrong PIN. Enter your PIN") && !iv.authed);
    keys("48210#"); run_ms(2500);                                       /* longer than the PIN */
    keys("482#"); run_ms(2500);
    CHECK(iv.st.wrong_pin == 3 && iv.st.locked_out == 1 && said("Wrong PIN. Goodbye"));
    run_ms(3000);
    CHECK(count_sent("AT+CHUP") == 1 && iv.state == 2 && nexec == 0);
    ring("+919800000001"); run_ms(1500);
    CHECK(count_sent("ATA") == 1 && iv.st.rejected_locked == 1);        /* still locked (no answer) */
    run_ms(15u * 60u * 1000u);
    ring("+919800000001"); run_ms(1500);
    CHECK(count_sent("ATA") == 2);                                       /* lock expired */
    ring("+919800000002"); run_ms(100);                                  /* (in call: ignored) */

    /* the other admin was not locked */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(2000); keys("1#2#3#"); run_ms(6000);   /* three wrong PINs of admin 1 */
    CHECK(iv.st.locked_out == 1);
    run_ms(5000);
    ring("+919800000002"); run_ms(1500);
    CHECK(count_sent("ATA") == 2 && iv.st.rejected_locked == 0);

    /* a RING that arrives right after a call ended is the tail of that call, not a new one */
    fresh(); run_ms(500);
    ring("+919811111111"); run_ms(1000);
    CHECK(count_sent("AT+CHUP") == 1 && iv.state == 2);
    ring("+919800000001"); run_ms(500);
    CHECK(count_sent("ATA") == 0 && iv.st.calls == 1);
    run_ms(2500);
    ring("+919800000001"); run_ms(1500);
    CHECK(count_sent("ATA") == 1);

    /* a right PIN clears the failures: two wrong, one right, then two wrong again are not three in a row */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(2000);
    keys("1#2#"); run_ms(6000);
    keys("4821#"); run_ms(2500);
    CHECK(iv.authed && iv.st.wrong_pin == 2);
    key('*'); run_ms(4000);
    CHECK(iv.state == 2);
    ring("+919800000001"); run_ms(3500);
    keys("3#4#"); run_ms(6000);
    CHECK(iv.st.wrong_pin == 4 && iv.st.locked_out == 0 && iv.state == 6);

    /* the longest PIN, with one digit more typed: no match; exactly the PIN: match */
    fresh(); strcpy(pin, "12345678"); run_ms(500);
    ring("+919800000001"); run_ms(2000);
    keys("123456789#"); run_ms(2500);
    CHECK(iv.st.wrong_pin == 1 && !iv.authed);
    keys("12345678#"); run_ms(2500);
    CHECK(iv.authed);

    /* keys outside a call are not even counted */
    fresh(); run_ms(500);
    key('1'); key('#');
    CHECK(iv.st.keys == 0 && iv.n_keys == 0);

    /* OK for ATA and NO CARRIER in the same moment: the call was not connected */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(60);
    rx_line("OK"); rx_line("NO CARRIER");
    run_ms(500);
    CHECK(iv.st.answered == 0 && iv.st.answer_failed == 1 && iv.state == 2);

    /* a '*' clears a half-typed PIN */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(2000);
    keys("12*4821#"); run_ms(2500);
    CHECK(iv.authed && iv.st.wrong_pin == 0);

    /* ---- the far end hangs up */
    login();
    rx_line("NO CARRIER"); run_ms(200);
    CHECK(iv.state == 2 && iv.st.remote_hangups == 1 && count_sent("AT+CHUP") == 0);
    key('1'); run_ms(1000);
    CHECK(nexec == 0);                                                  /* a key outside a call does nothing */
    run_ms(3000);
    ring("+919800000001"); run_ms(1500);
    CHECK(count_sent("ATA") == 2);                                       /* ready for the next call */

    /* ---- ATA fails (NO CARRIER as its answer) */
    fresh(); ata_ok = false; run_ms(500);
    ring("+919800000001"); run_ms(800);
    CHECK(iv.st.answer_failed == 1 && iv.state == 2 && count_sent("AT+QTONEDET=1") == 0 && count_sent("AT+CHUP") == 0);

    /* ---- the module cannot detect DTMF: say so and hang up, never leave the caller in a menu that cannot work */
    fresh(); dtmf_ok = false; run_ms(500);
    ring("+919800000001"); run_ms(4000);
    CHECK(iv.st.dtmf_unsupported == 1 && said("Keypad input is not available") && count_sent("AT+CHUP") == 1 && iv.state == 2);

    /* ---- nobody presses a key */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(30000);
    CHECK(iv.st.timeouts == 1 && said("Goodbye") && count_sent("AT+CHUP") == 1 && iv.state == 2);
    /* the same after login */
    login(); run_ms(30000);
    CHECK(iv.st.timeouts == 1 && count_sent("AT+CHUP") == 1);

    /* ---- speech never ends (no +QWTTS: 0): the wait is bounded */
    fresh(); tts_silent = true; run_ms(500);
    ring("+919800000001"); run_ms(60000);
    CHECK(iv.state == 2 && count_sent("AT+CHUP") == 1);

    /* ---- the call time limit */
    login();
    for (int i = 0; i < 40 && iv.state != 2; i++) { key('7'); run_ms(5000); }
    CHECK(iv.state == 2 && count_sent("AT+CHUP") == 1 && iv.st.timeouts == 0);

    /* ---- speak fails (QWTTS error: not in a call, say) */
    fresh(); run_ms(500);
    ring("+919800000001"); run_ms(60);
    call_active = false;                                                /* the module lost the call without telling us */
    run_ms(3000);
    CHECK(iv.st.speak_failed == 1 && count_sent("AT+CHUP") == 1 && iv.state == 2);
    return CHECK_DONE();
}
