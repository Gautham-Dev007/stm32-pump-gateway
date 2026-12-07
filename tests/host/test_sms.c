#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "at.h"
#include "check.h"
#include "sms.h"

/* ---------------------------------------------------------------- fake module */
static uint32_t T;
static at_t at;
static sms_t sms;
static bool modem_online;
static char cfg_admin[SMS_ADMINS][16];
static char cfg_pin[8];

typedef struct { char oa[24]; char text[200]; bool used; } stored_t;
static stored_t store[10];
static int qinistat_value;
static const char *reuse_text;   /* after the next delete, a new message takes the slot and is announced right behind the OK */
static int fail_cmgs;          /* fail this many CMGS */
static int fail_setup_cnmi;    /* fail CNMI this many times */
static char sent_to[16][24], sent_text[16][200];
static int nsent;
static char log_cmds[64][80];
static int nlog;
static char buf[512];
static size_t blen;
static bool in_prompt;
static char prompt_to[24];

static void feed_str(const char *s) { for (; *s; s++) at_rx(&at, (uint8_t)*s, T); }
static void rsp(const char *body) { char t[400]; snprintf(t, sizeof t, "\r\n%s\r\n", body); feed_str(t); }

static void command(const char *c)
{
    if (nlog < 64) snprintf(log_cmds[nlog++], 80, "%s", c);
    int n, idx;
    char to[24];
    if (!strcmp(c, "AT+CMGF=1") || !strcmp(c, "AT+CSCS=\"GSM\"") || !strcmp(c, "AT+CPMS=\"SM\",\"SM\",\"SM\"")) { rsp("OK"); return; }
    if (!strcmp(c, "AT+CNMI=2,1,0,0,0")) { if (fail_setup_cnmi > 0) { fail_setup_cnmi--; rsp("+CMS ERROR: 303"); } else rsp("OK"); return; }
    if (!strcmp(c, "AT+QINISTAT")) { char t[40]; snprintf(t, sizeof t, "+QINISTAT: %d\r\n\r\nOK", qinistat_value); rsp(t); return; }
    if (!strcmp(c, "AT+CMGL=\"ALL\"")) {
        char t[600] = "";
        for (int i = 0; i < 10; i++) if (store[i].used) {
            char l[300];
            snprintf(l, sizeof l, "+CMGL: %d,\"REC READ\",\"%s\",,\"26/12/06,10:00:00+22\"\r\n%s\r\n", i + 1, store[i].oa, store[i].text);
            strcat(t, l);
        }
        feed_str("\r\n"); feed_str(t); rsp("OK");
        return;
    }
    if (sscanf(c, "AT+CMGR=%d", &idx) == 1) {
        if (idx < 1 || idx > 10 || !store[idx - 1].used) { rsp("+CMS ERROR: 321"); return; }
        char t[400];
        snprintf(t, sizeof t, "+CMGR: \"REC UNREAD\",\"%s\",,\"26/12/06,10:00:00+22\"\r\n%s\r\n\r\nOK", store[idx - 1].oa, store[idx - 1].text);
        rsp(t);
        return;
    }
    if (sscanf(c, "AT+CMGD=%d", &idx) == 1) {
        if (idx < 1 || idx > 10 || !store[idx - 1].used) { rsp("+CMS ERROR: 321"); return; }
        store[idx - 1].used = false;
        rsp("OK");
        if (reuse_text) {
            snprintf(store[idx - 1].oa, sizeof store[idx - 1].oa, "+919876543210");
            snprintf(store[idx - 1].text, sizeof store[idx - 1].text, "%s", reuse_text);
            store[idx - 1].used = true;
            reuse_text = NULL;
            char t[40]; snprintf(t, sizeof t, "+CMTI: \"SM\",%d", idx); rsp(t);
        }
        return;
    }
    if (sscanf(c, "AT+CMGS=\"%23[^\"]\"", to) == 1) {
        snprintf(prompt_to, sizeof prompt_to, "%.23s", to);
        in_prompt = true;
        feed_str("\r\n> ");
        return;
    }
    n = 0; (void)n;
    rsp("ERROR");
}

static size_t modem_write(const void *d, size_t n, void *c)
{
    (void)c;
    const char *p = d;
    for (size_t i = 0; i < n; i++) {
        if (in_prompt) {
            if (p[i] == 0x1A) {
                in_prompt = false;
                buf[blen] = 0;
                if (fail_cmgs > 0) { fail_cmgs--; rsp("+CMS ERROR: 330"); }
                else {
                    if (nsent < 16) { snprintf(sent_to[nsent], 24, "%s", prompt_to); snprintf(sent_text[nsent], 200, "%.199s", buf); nsent++; }
                    rsp("+CMGS: 7\r\n\r\nOK");
                }
                blen = 0;
            } else if (blen < sizeof buf - 1) {
                buf[blen++] = p[i];
            }
        } else if (p[i] == '\r') {
            buf[blen] = 0;
            blen = 0;
            command(buf);
        } else if (blen < sizeof buf - 1) {
            buf[blen++] = p[i];
        }
    }
    return n;
}

/* ---------------------------------------------------------------- callbacks */
static char exec_log[8][96];
static int nexec;
static bool online_cb(void *c) { (void)c; return modem_online; }
static int exec_cb(const char *line, char *out, size_t n, void *c)
{
    (void)c;
    if (nexec < 8) snprintf(exec_log[nexec++], 96, "%s", line);
    if (!strncmp(line, "motor start", 11)) { snprintf(out, n, "motor started\n"); return 0; }
    if (!strncmp(line, "motor stop", 10)) { snprintf(out, n, "motor stopping"); return 0; }
    if (!strncmp(line, "motor reset", 11)) { snprintf(out, n, "refused: motor still hot"); return 1; }
    if (!strncmp(line, "config get", 10)) { snprintf(out, n, "%s = 450", line + 11); return 0; }
    if (!strncmp(line, "config set", 10)) { snprintf(out, n, "ok"); return 0; }
    snprintf(out, n, "?");
    return 0;
}
static size_t status_cb(char *out, size_t n, void *c) { (void)c; return (size_t)snprintf(out, n, "RUNNING 415V 10.0A"); }

static void run_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i += 10) {
        T += 10;
        at_poll(&at, T);
        sms_poll(&sms, T);
    }
}

static void put(int idx, const char *oa, const char *text)
{
    store[idx - 1].used = true;
    snprintf(store[idx - 1].oa, sizeof store[idx - 1].oa, "%s", oa);
    snprintf(store[idx - 1].text, sizeof store[idx - 1].text, "%s", text);
}
static void cmti(int idx) { char t[40]; snprintf(t, sizeof t, "+CMTI: \"SM\",%d", idx); rsp(t); }
static void urc_cmti(const char *l, void *c) { sms_on_cmti(c, l); }

static void fresh(void)
{
    memset(store, 0, sizeof store);
    memset(sent_to, 0, sizeof sent_to); memset(sent_text, 0, sizeof sent_text);
    nsent = 0; nlog = 0; nexec = 0; blen = 0; in_prompt = false;
    qinistat_value = 7; reuse_text = NULL; fail_cmgs = 0; fail_setup_cnmi = 0;
    modem_online = true;
    memset(cfg_admin, 0, sizeof cfg_admin);
    snprintf(cfg_admin[0], 16, "+919876543210");
    snprintf(cfg_admin[1], 16, "+912212345678");
    snprintf(cfg_pin, sizeof cfg_pin, "4711");
    at_init(&at, modem_write, NULL);
    sms_init(&sms, &at, (const char (*)[16])cfg_admin, cfg_pin, online_cb, exec_cb, status_cb, NULL);
    at_add_urc(&at, "+CMTI:", urc_cmti, &sms);
    T = 100000;
}
static int count_cmd(const char *c) { int n = 0; for (int i = 0; i < nlog; i++) if (!strcmp(log_cmds[i], c)) n++; return n; }

int main(void)
{
    /* number matching */
    CHECK(sms_number_match("+919876543210", "+919876543210"));
    CHECK(sms_number_match("+919876543210", "09876543210"));
    CHECK(sms_number_match("+919876543210", "9876543210"));
    CHECK(!sms_number_match("+919876543210", "+919876543211"));
    CHECK(!sms_number_match("+919876543210", "6543210"));      /* a short suffix is not enough */
    CHECK(!sms_number_match("+919876543210", "+19876543210")); /* another country, same last ten digits */
    CHECK(!sms_number_match("+919876543210", "+449876543210"));
    CHECK(!sms_number_match("", "+919876543210"));
    CHECK(!sms_number_match("+91 98765 43210", "+1 202 555 0100"));
    CHECK(sms_number_match("+91 98765 43210", "+919876543210"));

    /* setup order, then ready; nothing before the modem is online */
    fresh();
    modem_online = false;
    run_ms(2000);
    CHECK(nlog == 0 && !sms_ready(&sms));
    modem_online = true;
    run_ms(3000);
    CHECK(sms_ready(&sms));
    CHECK(nlog == 6 && !strcmp(log_cmds[0], "AT+CMGF=1") && !strcmp(log_cmds[1], "AT+CSCS=\"GSM\"") && !strcmp(log_cmds[2], "AT+CNMI=2,1,0,0,0")
          && !strcmp(log_cmds[3], "AT+CPMS=\"SM\",\"SM\",\"SM\"") && !strcmp(log_cmds[4], "AT+QINISTAT") && !strcmp(log_cmds[5], "AT+CMGL=\"ALL\""));

    /* SMS part of the module not initialised yet: waits and retries */
    fresh();
    qinistat_value = 1;
    run_ms(7000);
    CHECK(!sms_ready(&sms) && count_cmd("AT+QINISTAT") >= 3);
    qinistat_value = 3;
    run_ms(3000);
    CHECK(sms_ready(&sms));

    /* a failing setup step is retried, then waits 30 s */
    fresh();
    fail_setup_cnmi = 100;
    run_ms(15000);
    CHECK(!sms_ready(&sms) && count_cmd("AT+CNMI=2,1,0,0,0") == 3);
    fail_setup_cnmi = 0;
    run_ms(32000);
    CHECK(sms_ready(&sms));

    /* an authorised command: executed, answered to the admin number, message deleted */
    fresh();
    run_ms(3000);
    put(1, "+919876543210", "4711 START");
    cmti(1);
    run_ms(4000);
    CHECK(nexec == 1 && !strcmp(exec_log[0], "motor start"));
    CHECK(nsent == 1 && !strcmp(sent_to[0], "+919876543210") && !strcmp(sent_text[0], "OK: motor started"));
    CHECK(!store[0].used && sms.st.executed == 1 && sms.st.sent == 1 && sms.st.deleted == 1);

    /* STATUS, lower case, number written with a leading 0, extra spaces */
    put(2, "09876543210", "  4711   status  ");
    cmti(2);
    run_ms(4000);
    CHECK(nsent == 2 && !strcmp(sent_text[1], "RUNNING 415V 10.0A") && !strcmp(sent_to[1], "+919876543210"));

    /* a refused command answers ERR with the console's text */
    put(3, "+919876543210", "4711 RESET");
    cmti(3);
    run_ms(4000);
    CHECK(nsent == 3 && !strcmp(sent_text[2], "ERR refused: motor still hot") && sms.st.refused == 1);

    /* SET / GET / SAVE / CAL map to console lines; access control keys are refused */
    nexec = 0;
    put(1, "+919876543210", "4711 SET motor.ov 450");
    put(2, "+919876543210", "4711 GET motor.ov");
    put(3, "+919876543210", "4711 SET sms.pin 0000");
    put(4, "+919876543210", "4711 SET admin2 +910000000000");
    put(5, "+919876543210", "4711 SAVE");
    put(6, "+919876543210", "4711 CAL 1 gain 1000000");
    for (int i = 1; i <= 6; i++) cmti(i);
    run_ms(20000);
    CHECK(nexec == 4 && !strcmp(exec_log[0], "config set motor.ov 450") && !strcmp(exec_log[1], "config get motor.ov")
          && !strcmp(exec_log[2], "config save") && !strcmp(exec_log[3], "cal 1 gain 1000000"));
    CHECK(nsent == 3 + 6);
    CHECK(!strcmp(sent_text[3 + 0], "OK: ok") && !strcmp(sent_text[3 + 1], "OK: motor.ov = 450"));
    CHECK(!strcmp(sent_text[3 + 2], "ERR not allowed by remote command") && !strcmp(sent_text[3 + 3], "ERR not allowed by remote command"));
    /* the SIM endpoint whitelist is access control too; the other sim.* settings are not */
    put(7, "+919876543210", "4711 SET sim.whitelist evil.example");
    cmti(7);
    run_ms(5000);
    CHECK(nexec == 4 && nsent == 3 + 7 && !strcmp(sent_text[3 + 6], "ERR not allowed by remote command"));

    /* unknown command, missing arguments */
    nexec = 0;
    put(1, "+919876543210", "4711 FORMAT");
    put(2, "+919876543210", "4711 SET");
    put(3, "+919876543210", "4711");
    for (int i = 1; i <= 3; i++) cmti(i);
    run_ms(15000);
    CHECK(nexec == 0 && sms.st.bad_command >= 3);

    /* unauthorised sender: no command, no reply, deleted anyway */
    fresh();
    run_ms(3000);
    put(1, "+919000000000", "4711 START");
    cmti(1);
    run_ms(3000);
    CHECK(nexec == 0 && nsent == 0 && !store[0].used && sms.st.ignored_sender == 1 && sms.st.deleted == 1);

    /* wrong PIN: no reply; the third in a row locks the admin, even for the right PIN */
    put(1, "+919876543210", "0000 START"); cmti(1); run_ms(3000);
    put(1, "+919876543210", "1234 START"); cmti(1); run_ms(3000);
    CHECK(nexec == 0 && nsent == 0 && sms.st.wrong_pin == 2);
    put(1, "+919876543210", "4711 STATUS"); cmti(1); run_ms(3000);   /* the right PIN resets the count */
    CHECK(nsent == 1);
    put(1, "+919876543210", "0000 START"); cmti(1); run_ms(3000);
    put(1, "+919876543210", "0000 START"); cmti(1); run_ms(3000);
    put(1, "+919876543210", "0000 START"); cmti(1); run_ms(3000);
    put(1, "+919876543210", "4711 STATUS"); cmti(1); run_ms(3000);
    CHECK(nsent == 1 && sms.st.locked_rx == 1);                       /* locked */
    put(2, "+912212345678", "4711 STATUS"); cmti(2); run_ms(3000);     /* the other admin is not affected */
    CHECK(nsent == 2 && !strcmp(sent_to[1], "+912212345678"));
    run_ms(15u * 60u * 1000u);
    put(1, "+919876543210", "4711 STATUS"); cmti(1); run_ms(3000);
    CHECK(nsent == 3);                                                 /* lock expired */

    /* a PIN that only starts like the right one, or is a part of it, is wrong */
    fresh();
    run_ms(3000);
    put(1, "+919876543210", "47110 START"); cmti(1); run_ms(3000);
    put(1, "+919876543210", "471 START"); cmti(1); run_ms(3000);
    put(1, "+919876543210", "47119999 START"); cmti(1); run_ms(3000);
    CHECK(nexec == 0 && nsent == 0 && sms.st.wrong_pin == 3);

    /* no PIN configured: SMS commands are off */
    fresh();
    cfg_pin[0] = 0;
    run_ms(3000);
    put(1, "+919876543210", " START"); cmti(1); run_ms(3000);
    put(2, "+919876543210", "START"); cmti(2); run_ms(3000);
    CHECK(nexec == 0 && nsent == 0 && sms.st.ignored_disabled == 2);

    /* messages that arrived while we were down are found by the list at start */
    fresh();
    put(3, "+919876543210", "4711 STOP");
    put(5, "+919111111111", "4711 START");
    run_ms(8000);
    CHECK(nexec == 1 && !strcmp(exec_log[0], "motor stop") && nsent == 1 && !store[2].used && !store[4].used);

    /* text that looks like a URC or a final result code cannot fake anything */
    fresh();
    run_ms(3000);
    put(1, "+919876543210", "4711 SET apn x\n+QIURC: \"pdpdeact\",1\nRDY");
    cmti(1);
    run_ms(5000);
    CHECK(nexec == 1);                       /* the whole body arrived (no line taken for a URC) */
    put(2, "+919876543210", "4711 START\nOK\n+CMTI: \"SM\",9");
    cmti(2);
    run_ms(6000);
    CHECK(!store[1].used);                   /* deleted although the body contained OK */
    CHECK(at.stats.urcs <= 3);

    /* an index that no longer exists is dropped */
    fresh();
    run_ms(3000);
    cmti(7);
    run_ms(3000);
    CHECK(sms.st.read_errors == 1 && sms_ready(&sms));

    /* the same index twice: read once */
    fresh();
    run_ms(3000);
    put(1, "+919876543210", "4711 START");
    cmti(1); cmti(1);
    run_ms(5000);
    CHECK(nexec == 1);

    /* a new message in the slot that is just being deleted is not lost (the module reuses the index at once) */
    fresh();
    run_ms(3000);
    put(1, "+919876543210", "4711 START");
    reuse_text = "4711 STOP";
    cmti(1);
    run_ms(8000);
    CHECK(nexec == 2 && !strcmp(exec_log[1], "motor stop"));

    /* alarm: to every admin, same text not repeated within 60 s */
    fresh();
    run_ms(3000);
    CHECK(sms_alarm(&sms, "ALARM trip overload", T) == 2);
    run_ms(8000);
    CHECK(nsent == 2 && !strcmp(sent_to[0], "+919876543210") && !strcmp(sent_to[1], "+912212345678") && !strcmp(sent_text[0], "ALARM trip overload"));
    CHECK(sms_alarm(&sms, "ALARM trip overload", T) == 0);
    CHECK(sms_alarm(&sms, "ALARM trip dry run", T) == 2);
    run_ms(60000);
    CHECK(sms_alarm(&sms, "ALARM trip overload", T) == 2);
    run_ms(8000);
    CHECK(nsent == 6);

    /* an alarm raised while the modem is offline is sent when it comes online */
    fresh();
    modem_online = false;
    sms_alarm(&sms, "ALARM lockout", T);
    run_ms(3000);
    CHECK(nsent == 0);
    modem_online = true;
    run_ms(10000);
    CHECK(nsent == 2);

    /* a failed send is tried once more, then dropped and counted */
    fresh();
    run_ms(3000);
    fail_cmgs = 1;
    sms_send(&sms, "+919876543210", "hello", T);
    run_ms(12000);
    CHECK(nsent == 1 && sms.st.sent == 1 && sms.st.send_failed == 0);
    fail_cmgs = 5;
    sms_send(&sms, "+919876543210", "hello", T);
    run_ms(20000);
    CHECK(sms.st.send_failed == 1 && sms.o_count == 0);

    /* outbox limit, long text cut, control characters replaced, bad number refused */
    fresh();
    modem_online = false;
    for (int i = 0; i < SMS_OUTBOX; i++) CHECK(sms_send(&sms, "+919876543210", "x", T) == 0);
    CHECK(sms_send(&sms, "+919876543210", "x", T) == -1);
    fresh();
    char longtext[400];
    memset(longtext, 'a', sizeof longtext - 1); longtext[sizeof longtext - 1] = 0;
    CHECK(sms_send(&sms, "+919876543210", longtext, T) == 0 && strlen(sms.out[0].text) == SMS_TEXT_MAX);
    CHECK(sms_send(&sms, "+919876543210", "a\x1a" "b\x1b" "c\n", T) == 0 && !strcmp(sms.out[1].text, "a?b?c;"));
    CHECK(sms_send(&sms, "+91\"; AT+CFUN=0", "x", T) == -1 && sms_send(&sms, "", "x", T) == -1);

    /* the modem goes offline and comes back: setup is done again */
    fresh();
    run_ms(3000);
    int before = count_cmd("AT+CMGF=1");
    modem_online = false;
    run_ms(500);
    modem_online = true;
    run_ms(3000);
    CHECK(count_cmd("AT+CMGF=1") == before + 1 && sms_ready(&sms));

    return CHECK_DONE();
}
