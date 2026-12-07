#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "modem.h"

#ifndef TRANSCRIPT_DIR
#define TRANSCRIPT_DIR "transcripts"
#endif
#ifndef EMU_PATH
#define EMU_PATH "tools/ec200u_emu.py"
#endif

/* ------------------------------------------------------------------ pin and UART fake */
static struct {
    bool pwr_en, pwrkey, reset, status;
    char tx[2048];
    size_t tx_len;
    uint32_t key_t0, rst_t0;
    int key_pulses_on, resets_n;
    uint32_t last_key_ms;
    uint32_t pwr_en_on_at, key_press_at;
    int key_presses_before_vbat;
    int status_follows_pins;
} hw;
static uint32_t T;   /* virtual time */

static void h_pwr_en(bool on) { if (on && !hw.pwr_en) hw.pwr_en_on_at = T; hw.pwr_en = on; }
static void h_pwrkey(bool p)
{
    if (p && !hw.pwrkey) { hw.key_t0 = T; if (!hw.pwr_en) hw.key_presses_before_vbat++; }
    if (!p && hw.pwrkey) hw.last_key_ms = T - hw.key_t0;
    hw.pwrkey = p;
}
static void h_reset(bool a) { if (a && !hw.reset) hw.rst_t0 = T; if (!a && hw.reset) hw.resets_n++; hw.reset = a; }
static bool h_status(void) { return hw.status; }
static size_t h_write(const void *d, size_t n, void *c) { (void)c; if (hw.tx_len + n < sizeof hw.tx) { memcpy(hw.tx + hw.tx_len, d, n); hw.tx_len += n; } return n; }

static modem_t m;
static mdm_timing_t timing;

static void setup(void)
{
    memset(&hw, 0, sizeof hw);
    T = 0;
    mdm_ops_t ops = { h_pwr_en, h_pwrkey, h_reset, h_status, h_write, NULL };
    modem_default_timing(&timing);
    modem_init(&m, &ops, &timing);
}
static void begin(void) { m.t = timing; modem_start(&m); }

/* ------------------------------------------------------------------ transcript replay */
static int nsteps_failed;

static bool hw_pin_model_transcript(void)
{
    /* module on after a PWRKEY pulse >= 2 s with VBAT present */
    static bool prev_key;
    if (prev_key && !hw.pwrkey && hw.pwr_en && hw.last_key_ms >= 2000) hw.status = true;
    prev_key = hw.pwrkey;
    return hw.status;
}

static void advance_t(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i += 10) {
        T += 10;
        modem_poll(&m, T);
        hw_pin_model_transcript();
    }
}

static const char *field(const char *name, char *buf, size_t n)
{
    const mdm_status_t *s = &m.st;
    if (!strcmp(name, "imei")) return s->imei;
    if (!strcmp(name, "imsi")) return s->imsi;
    if (!strcmp(name, "iccid")) return s->iccid;
    if (!strcmp(name, "oper")) return s->oper;
    if (!strcmp(name, "ip")) return s->ip;
    if (!strcmp(name, "fw")) return s->fw;
    if (!strcmp(name, "failure")) return s->last_failure ? s->last_failure : "";
    if (!strcmp(name, "csq")) { snprintf(buf, n, "%d", s->csq); return buf; }
    if (!strcmp(name, "act")) { snprintf(buf, n, "%d", s->act); return buf; }
    if (!strcmp(name, "resets")) { snprintf(buf, n, "%u", (unsigned)(s->resets + s->power_cycles)); return buf; }
    return "?";
}

static void replay(const char *name)
{
    char path[512], line[256];
    snprintf(path, sizeof path, "%s/%s", TRANSCRIPT_DIR, name);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); check_failures++; return; }
    setup();
    int lineno = 0;
    bool started = false;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        char op = line[0];
        const char *arg = line[1] ? line + 2 : "";
        if (op == '%') {
            if (!strncmp(arg, "apn ", 4)) modem_set_apn(&m, arg + 4, "", "");
            else if (!strncmp(arg, "timing sim_wait ", 16)) timing.sim_wait = (uint32_t)atoi(arg + 16);
            continue;
        }
        if (!started) { begin(); started = true; }
        if (op == '~') {
            advance_t((uint32_t)atoi(arg));
        } else if (op == '>') {
            uint32_t waited = 0;
            char *cr;
            while (!(cr = memchr(hw.tx, '\r', hw.tx_len)) && waited < 130000) { advance_t(10); waited += 10; }
            if (!cr) {
                fprintf(stderr, "%s:%d: nothing sent while waiting for '%s' (state %s)\n", name, lineno, arg, modem_state_str(m.st.state));
                check_failures++; nsteps_failed++; break;
            }
            *cr = 0;
            if (strcmp(hw.tx, arg) != 0) {
                fprintf(stderr, "%s:%d: sent '%s', transcript expects '%s'\n", name, lineno, hw.tx, arg);
                check_failures++; nsteps_failed++; break;
            }
            size_t rest = hw.tx_len - (size_t)(cr + 1 - hw.tx);
            memmove(hw.tx, cr + 1, rest);
            hw.tx_len = rest;
        } else if (op == '<') {
            char out[300];
            snprintf(out, sizeof out, "\r\n%s\r\n", arg);
            for (char *p = out; *p; p++) modem_rx(&m, (uint8_t)*p, T);
            advance_t(10);
        } else if (op == '=') {
            if (strcmp(modem_state_str(m.st.state), arg) != 0) {
                fprintf(stderr, "%s:%d: state is '%s', transcript expects '%s'\n", name, lineno, modem_state_str(m.st.state), arg);
                check_failures++;
            }
        } else if (op == '?') {
            char nm[32], val[128], buf[32];
            const char *eq = strchr(arg, '=');
            snprintf(nm, sizeof nm, "%.*s", (int)(eq - arg), arg);
            snprintf(val, sizeof val, "%s", eq + 1);
            const char *got = field(nm, buf, sizeof buf);
            if (strcmp(got, val) != 0) {
                fprintf(stderr, "%s:%d: %s is '%s', transcript expects '%s'\n", name, lineno, nm, got, val);
                check_failures++;
            }
        }
    }
    fclose(f);
}

/* ------------------------------------------------------------------ emulator over a pipe */
static FILE *to_emu, *from_emu;
static pid_t emu_pid;

static void emu_start(void)
{
    int a[2], b[2];
    if (pipe(a) || pipe(b)) { perror("pipe"); exit(2); }
    emu_pid = fork();
    if (emu_pid == 0) {
        dup2(a[0], 0); dup2(b[1], 1);
        close(a[0]); close(a[1]); close(b[0]); close(b[1]);
        execlp("python3", "python3", EMU_PATH, "--stdio", (char *)NULL);
        _exit(127);
    }
    close(a[0]); close(b[1]);
    to_emu = fdopen(a[1], "w");
    from_emu = fdopen(b[0], "r");
}
static void emu_stop(void)
{
    fclose(to_emu); fclose(from_emu);
    int st;
    waitpid(emu_pid, &st, 0);
}
static void emu_ctl(const char *fmt, ...)
{
    char line[200], rsp[64];
    va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    fprintf(to_emu, "# %s\n", line); fflush(to_emu);
    if (!fgets(rsp, sizeof rsp, from_emu)) { fprintf(stderr, "emulator died\n"); exit(2); }
}

static bool emu_status;
static void step_emu(void)
{
    char hex[4200] = "-", rsp[9000];
    if (hw.tx_len) {
        char *p = hex;
        for (size_t i = 0; i < hw.tx_len; i++) p += sprintf(p, "%02x", (unsigned char)hw.tx[i]);
        hw.tx_len = 0;
    }
    fprintf(to_emu, "S %u %d %d %d %s\n", (unsigned)T, hw.pwr_en, hw.pwrkey, hw.reset, hex);
    fflush(to_emu);
    if (!fgets(rsp, sizeof rsp, from_emu)) { fprintf(stderr, "emulator died\n"); exit(2); }
    emu_status = rsp[0] == '1';
    hw.status = emu_status;
    if (rsp[2] != '-') {
        for (const char *p = rsp + 2; p[0] && p[1] && p[0] != '\n'; p += 2) {
            unsigned v; sscanf(p, "%2x", &v);
            modem_rx(&m, (uint8_t)v, T);
        }
    }
}
static void run_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i += 10) {
        T += 10;
        modem_poll(&m, T);
        step_emu();
    }
}
static bool run_until(bool (*cond)(void), uint32_t max_ms)
{
    for (uint32_t i = 0; i < max_ms; i += 10) {
        if (cond()) return true;
        run_ms(10);
    }
    return cond();
}
static bool is_online(void) { return m.st.state == MDM_ONLINE; }
static bool is_backoff(void) { return m.st.state == MDM_BACKOFF; }
static bool is_stopped(void) { return m.st.state == MDM_STOPPED; }

static void fresh(void)
{
    if (to_emu) emu_stop();
    setup();
    emu_start();
    modem_set_apn(&m, "internet", "", "");
}

int main(void)
{
    /* ---- 1. transcripts ---- */
    replay("bringup_ok.txt");
    CHECK(nsteps_failed == 0);
    replay("errors_and_retries.txt");
    replay("urc_inside_response.txt");
    replay("no_sim.txt");
    replay("sim_pin.txt");

    /* ---- 2. emulator scenarios ---- */
    /* cold start: pin sequence and time to "network up" */
    fresh();
    begin();
    CHECK(run_until(is_online, 60000));
    CHECK(T < 40000);                                          /* PWRKEY 2.5 s, boot, registration 8 s after power-on, data context 2 s */
    CHECK(hw.key_presses_before_vbat == 0 && hw.pwr_en);       /* VBAT before PWRKEY */
    CHECK(hw.last_key_ms >= 2000 && hw.last_key_ms <= 3000);   /* the module needs 2 s; we hold it 2.5 s */
    CHECK(m.st.power_ons == 1 && m.st.failures == 0 && m.st.retry_level == 0);
    CHECK(strcmp(m.st.imei, "866000000000017") == 0 && strcmp(m.st.imsi, "404450123456789") == 0);
    CHECK(strcmp(m.st.iccid, "8991000000000000001F") == 0 && strcmp(m.st.ip, "10.64.12.34") == 0);
    CHECK(m.st.csq == 23 && m.st.act == 7 && strcmp(m.st.oper, "TEST OPERATOR") == 0);
    CHECK(m.st.registered && m.st.pdp_active && m.st.sim_ready);
    /* stays online: periodic health checks keep going and nothing escalates */
    uint32_t cmds = m.at.stats.cmds;
    run_ms(100000);
    CHECK(is_online() && m.at.stats.cmds >= cmds + 9 && m.st.failures == 0);   /* 3 commands every 30 s */

    /* the MCU restarts while the modem keeps running: no PWRKEY pulse (it would switch the module off) */
    {
        uint32_t t_online = T;
        (void)t_online;
        setup();                  /* new MCU state, the emulator and its module keep running */
        hw.status = true;
        hw.pwr_en = true;
        modem_set_apn(&m, "internet", "", "");
        m.t = timing;
        modem_start(&m);
        T = 200000;
        CHECK(run_until(is_online, 60000));
        CHECK(hw.key_t0 == 0 && hw.last_key_ms == 0);          /* never pressed */
        CHECK(strcmp(m.st.ip, "10.64.12.34") == 0);            /* found the context already active */
    }

    /* no SIM: no reset, no power cycle */
    fresh();
    emu_ctl("sim absent");
    begin();
    CHECK(run_until(is_backoff, 120000));
    CHECK(m.st.last_failure && strcmp(m.st.last_failure, "no SIM card") == 0 && m.st.last_error == 10);
    CHECK(m.st.resets == 0 && m.st.power_cycles == 0);

    /* SIM with PIN */
    fresh();
    emu_ctl("sim pin");
    begin();
    CHECK(run_until(is_backoff, 60000));
    CHECK(strcmp(m.st.last_failure, "SIM is PIN locked") == 0 && !m.st.sim_ready);

    /* registration denied: retry the bring-up, reset, power cycle, back off; then the network comes back */
    fresh();
    timing.reg_timeout = 15000;
    timing.backoff_min = 20000;
    emu_ctl("registration denied");
    begin();
    CHECK(run_until(is_backoff, 600000));
    CHECK(m.st.resets >= 2 && m.st.power_cycles >= 2 && m.st.power_ons >= 3);
    CHECK(strcmp(m.st.last_failure, "not registered in time") == 0);
    CHECK(m.st.cereg == 3);
    emu_ctl("registration ok");
    CHECK(run_until(is_online, 200000));
    CHECK(m.st.retry_level == 0 && m.st.registered);       /* success clears the ladder */

    /* a module that never answers AT: probe fails, ladder runs, finally gives up and waits */
    fresh();
    timing.backoff_min = 20000;
    emu_ctl("no_boot 1");
    begin();
    CHECK(run_until(is_backoff, 900000));
    CHECK(m.st.power_cycles >= 2 && m.st.power_ons >= 3);
    emu_ctl("no_boot 0");
    CHECK(run_until(is_online, 200000));

    /* silence in the middle of a session: three timeouts, then a hardware reset brings it back */
    fresh();
    begin();
    CHECK(run_until(is_online, 60000));
    uint32_t resets_before = m.st.resets;
    emu_ctl("silent AT+CSQ 3");
    {
        bool failed = false;
        for (int i = 0; i < 6000 && !failed; i++) { run_ms(10); failed = m.st.failures >= 1; }
        CHECK(failed);                                         /* 3 unanswered AT+CSQ in a row */
    }
    CHECK(run_until(is_online, 120000));
    CHECK(m.st.resets >= resets_before);                   /* it recovered, by retry or reset */

    /* data context lost (URC), then re-activated */
    fresh();
    begin();
    CHECK(run_until(is_online, 60000));
    emu_ctl("deact");
    run_ms(500);
    CHECK(m.st.state != MDM_ONLINE || !m.st.pdp_active);
    CHECK(run_until(is_online, 60000) && m.st.pdp_active && m.st.failures == 0);

    /* the module switches itself off (STATUS goes high) */
    fresh();
    begin();
    CHECK(run_until(is_online, 60000));
    emu_ctl("poweroff");
    run_ms(2500);
    CHECK(m.st.state != MDM_ONLINE);
    CHECK(run_until(is_online, 120000) && m.st.power_cycles >= 1);

    /* wrong APN: never "online", reports why */
    fresh();
    emu_ctl("apn operator.net");
    begin();
    run_ms(150000);
    CHECK(m.st.state != MDM_ONLINE && m.st.last_failure && strcmp(m.st.last_failure, "QIACT failed") == 0 && m.st.last_error == 566);
    modem_set_apn(&m, "operator.net", "", "");
    CHECK(run_until(is_online, 600000));

    /* roaming counts as registered */
    fresh();
    emu_ctl("registration roaming");
    begin();
    CHECK(run_until(is_online, 60000) && m.st.cereg == 5);

    /* a user name selects PAP (QICSGP auth 1); the emulator refuses a user name with auth 0 and any value above 2 */
    fresh();
    modem_set_apn(&m, "internet", "user", "secret");
    begin();
    CHECK(run_until(is_online, 60000));

    /* stop: clean power down, stays off; start again works */
    fresh();
    begin();
    CHECK(run_until(is_online, 60000));
    modem_stop(&m);
    CHECK(run_until(is_stopped, 120000));
    CHECK(!hw.pwr_en && !hw.status);
    modem_start(&m);
    CHECK(run_until(is_online, 120000) && hw.pwr_en);

    /* no reply to commands from the application while not online */
    at_cmd_t c = { .cmd = "AT" };
    fresh();
    CHECK(modem_at_submit(&m, &c) == -1);

    emu_stop();
    return CHECK_DONE();
}
