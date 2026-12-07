#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "esp.h"

/* ---------------- fake module ---------------- */
static struct {
    char in[300]; size_t in_len;           /* bytes from the firmware */
    char out[2000]; size_t out_len, out_pos;
    char cmds[40][160]; int ncmds;
    int data_wait; char data[ESP_REPLY_MAX + 8]; size_t data_len;
    char attr[ESP_REPLY_MAX + 8];          /* characteristic 2 value */
    bool en, mute, echo, print_ready, bleinit_error;
    uint32_t en_up_ms, en_down_ms;
    int en_rises; uint32_t rise_at[12];
    int adv_starts;
    const char *fail_prefix;               /* answer ERROR to commands starting with this */
} M;

static uint32_t now;
static void say(const char *s) { size_t n = strlen(s); if (M.out_len + n < sizeof M.out) { memcpy(M.out + M.out_len, s, n); M.out_len += n; } }
static void ok(void) { say("\r\nOK\r\n"); }

static void command(const char *line)
{
    if (M.ncmds < 40) snprintf(M.cmds[M.ncmds++], sizeof M.cmds[0], "%s", line);
    if (M.echo) { say(line); say("\r\n"); }
    if (M.fail_prefix && !strncmp(line, M.fail_prefix, strlen(M.fail_prefix))) { say("\r\nERROR\r\n"); return; }
    if (!strcmp(line, "ATE0")) { M.echo = false; ok(); }
    else if (!strcmp(line, "AT")) ok();
    else if (!strcmp(line, "AT+BLEINIT=2")) { if (M.bleinit_error) say("\r\nERROR\r\n"); else ok(); }
    else if (!strncmp(line, "AT+BLENAME=", 11)) ok();
    else if (!strcmp(line, "AT+BLEGATTSSRVCRE") || !strcmp(line, "AT+BLEGATTSSRVSTART")) ok();
    else if (!strcmp(line, "AT+BLEADVSTART")) { M.adv_starts++; ok(); }
    else if (!strncmp(line, "AT+BLEGATTSSETATTR=1,2,,", 24)) { M.data_wait = atoi(line + 24); M.data_len = 0; say("\r\n>"); }
    else say("\r\nERROR\r\n");
}

static size_t fake_write(const void *d, size_t n, void *c)
{
    (void)c;
    if (M.mute || !M.en) return n;
    const char *p = d;
    for (size_t i = 0; i < n; i++) {
        if (M.data_wait > 0) {
            M.data[M.data_len++] = p[i];
            if ((int)M.data_len == M.data_wait) { memcpy(M.attr, M.data, M.data_len); M.attr[M.data_len] = '\0'; M.data_wait = 0; ok(); }
            continue;
        }
        if (p[i] == '\r') { M.in[M.in_len] = '\0'; if (M.in_len) command(M.in); M.in_len = 0; }
        else if (p[i] != '\n' && M.in_len + 1 < sizeof M.in) M.in[M.in_len++] = p[i];
    }
    return n;
}

static void pin_en(bool run)
{
    if (run && !M.en) {
        M.en_up_ms = now; if (M.en_rises < 12) M.rise_at[M.en_rises] = now; M.en_rises++;
        M.echo = true;
        say("\r\nets Jun  8 2016 00:22:57\r\n\r\nrst:0x1 (POWERON_RESET),boot:0x13\r\n");
        if (M.print_ready) say("\r\nready\r\n");
    }
    if (!run && M.en) M.en_down_ms = now;
    M.en = run;
}

/* ---------------- remote command environment ---------------- */
static char last_exec[160]; static int n_exec;
static int fake_exec(const char *line, char *out, size_t n, void *ctx) { (void)ctx; snprintf(last_exec, sizeof last_exec, "%s", line); n_exec++; snprintf(out, n, "done"); return 0; }
static size_t fake_status(char *out, size_t n, void *ctx) { (void)ctx; return (size_t)snprintf(out, n, "RUNNING"); }

static esp_t E;
static char pin[8] = "4821";

static void fresh(const char *name)
{
    memset(&M, 0, sizeof M);
    M.print_ready = true;
    now = 1000; n_exec = 0; last_exec[0] = '\0';
    esp_ops_t ops = { pin_en, fake_write, NULL };
    rcmd_env_t env = { .exec = fake_exec, .status = fake_status };
    strcpy(pin, "4821");
    esp_init(&E, &ops, &env, pin, name);
}

static void run(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        now++;
        while (M.out_pos < M.out_len) esp_rx(&E, (uint8_t)M.out[M.out_pos++], now);
        M.out_pos = M.out_len = 0;
        esp_poll(&E, now);
    }
}

static int count_cmd(const char *prefix) { int k = 0; for (int i = 0; i < M.ncmds; i++) if (!strncmp(M.cmds[i], prefix, strlen(prefix))) k++; return k; }

static void write_to(const char *srvchar, const char *text)    /* a client write, as the module prints it */
{
    char l[400];
    snprintf(l, sizeof l, "\r\n+WRITE:0,%s,,%u,%s\r\n", srvchar, (unsigned)strlen(text), text);
    say(l);
}
static void cmd_write(const char *text) { write_to("1,3", text); }
static void connect_client(void) { say("\r\n+BLECONN:0,\"60:51:42:fe:98:aa\"\r\n"); }

int main(void)
{
    /* ---- the write line ---- */
    esp_write_t w;
    CHECK(esp_parse_write("+WRITE:0,1,3,,5,hello", &w) == 0 && w.conn == 0 && w.srv == 1 && w.chr == 3 && !w.has_desc && w.len == 5 && !strcmp(w.value, "hello"));
    CHECK(esp_parse_write("+WRITE:0,1,3,,9,a,b, c,d", &w) == 0 && !strcmp(w.value, "a,b, c,d") && w.len == 9);   /* commas belong to the value */
    CHECK(esp_parse_write("+WRITE:0,1,6,1,2,12", &w) == 0 && w.has_desc && w.chr == 6 && !strcmp(w.value, "12"));
    CHECK(esp_parse_write("+WRITE:0,1,3,,0,", &w) == 0 && w.len == 0 && w.value[0] == '\0');
    CHECK(esp_parse_write("+WRITE:0,1,3,5,hello", &w) == -1);          /* a field missing */
    CHECK(esp_parse_write("+WRITE:x,1,3,,5,hello", &w) == -1);
    CHECK(esp_parse_write("+WRITE:,1,3,,5,hello", &w) == -1);
    CHECK(esp_parse_write("+WRITE:0,1,3,,5", &w) == -1);
    CHECK(esp_parse_write("+READ:0,1,3,,5,hello", &w) == -1);
    { char big[201]; memset(big, 'a', 200); big[200] = 0; char l[300]; snprintf(l, sizeof l, "+WRITE:0,1,3,,200,%s", big); CHECK(esp_parse_write(l, &w) == -1); }

    /* ---- start-up: the order of the commands and the reset pulse ---- */
    fresh("CTX-GW");
    esp_start(&E, now);
    CHECK(!M.en);
    run(200);
    CHECK(M.en && M.en_rises == 1);
    run(500);
    CHECK(E.state == ES_ADVERTISING);
    CHECK(M.ncmds == 6 && !strcmp(M.cmds[0], "ATE0") && !strcmp(M.cmds[1], "AT+BLEINIT=2") && !strcmp(M.cmds[2], "AT+BLENAME=\"CTX-GW\"") &&
          !strcmp(M.cmds[3], "AT+BLEGATTSSRVCRE") && !strcmp(M.cmds[4], "AT+BLEGATTSSRVSTART") && !strcmp(M.cmds[5], "AT+BLEADVSTART"));
    CHECK(M.adv_starts == 1 && E.st.resets == 1 && E.st.init_failures == 0);
    CHECK(M.en_up_ms == 1100 || M.en_up_ms == 1101);       /* EN was low for the reset time before it went high */

    /* ---- a client writes a command ---- */
    connect_client(); run(20);
    CHECK(E.state == ES_CONNECTED && E.conn == 0 && E.st.connects == 1);
    cmd_write("4821 SET apn internet"); run(100);
    CHECK(n_exec == 1 && !strcmp(last_exec, "config set apn internet") && E.st.executed == 1);
    CHECK(!strcmp(M.attr, "OK: done") && E.st.replies == 1);
    cmd_write("  4821   START  "); run(100);                          /* spaces around are allowed */
    CHECK(n_exec == 2 && !strcmp(last_exec, "motor start") && !strcmp(M.attr, "OK: done"));
    cmd_write("4821 STATUS"); run(100);
    CHECK(!strcmp(M.attr, "RUNNING"));
    cmd_write("4821 FLY"); run(100);
    CHECK(E.st.bad == 1 && !strncmp(M.attr, "ERR unknown", 11) && n_exec == 2 + 0 + 0);

    /* ---- what BLE may set ---- */
    cmd_write("4821 SET admin1 +919876543210"); run(100);
    CHECK(!strcmp(last_exec, "config set admin1 +919876543210") && !strcmp(M.attr, "OK: done"));      /* numbers: yes */
    cmd_write("4821 SET mqtt.host broker.example.com"); run(100);
    CHECK(!strcmp(last_exec, "config set mqtt.host broker.example.com"));                             /* server: yes */
    int before = n_exec;
    cmd_write("4821 SET sms.pin 1111"); run(100);
    cmd_write("4821 SET mqtt.key abc"); run(100);
    cmd_write("4821 SET mqtt.pass abc"); run(100);
    cmd_write("4821 SET sim.whitelist x.com"); run(100);
    CHECK(n_exec == before && E.st.refused == 4 && !strncmp(M.attr, "ERR not allowed", 15));          /* secrets: no */

    /* ---- wrong PIN, lock, no PIN ---- */
    cmd_write("0000 START"); run(100);
    CHECK(E.st.denied == 1 && !strcmp(M.attr, "ERR denied") && !E.locked);
    cmd_write("4821 STOP"); run(100);                                     /* a right PIN clears the count */
    cmd_write("1 START"); run(100); cmd_write("2 START"); run(100);
    CHECK(!E.locked);
    cmd_write("3 START"); run(100);
    CHECK(E.locked && E.st.denied == 4);
    before = n_exec;
    cmd_write("4821 START"); run(100);
    CHECK(n_exec == before && E.st.locked == 1 && !strcmp(M.attr, "ERR denied"));    /* locked: not even the right PIN */
    run(14u * 60u * 1000u);
    cmd_write("4821 START"); run(100);
    CHECK(E.locked && n_exec == before && E.st.locked == 2);                   /* still locked a minute before the end */
    run(61u * 1000u);
    connect_client();
    cmd_write("4821 START"); run(100);
    CHECK(!E.locked && n_exec == before + 1);
    pin[0] = '\0';
    cmd_write(" START"); run(100); cmd_write("START"); run(100);
    CHECK(n_exec == before + 1 && !strcmp(M.attr, "ERR denied"));          /* no PIN set: commands are off */
    cmd_write("   "); run(100);                                            /* an empty PIN is not a PIN */
    CHECK(n_exec == before + 1 && E.st.bad == 1 && !strcmp(M.attr, "ERR denied"));
    strcpy(pin, "4821");

    /* ---- a PIN that only starts like the right one ---- */
    before = n_exec;
    cmd_write("48219 START"); run(100);
    cmd_write("482 START"); run(100);
    CHECK(n_exec == before && !strcmp(M.attr, "ERR denied"));
    cmd_write("4821 STATUS"); run(100);                                   /* clears the two wrong PINs */

    /* ---- writes that are not ours ---- */
    uint32_t ign = E.st.ignored;
    before = n_exec;
    write_to("1,2", "4821 START"); run(50);                                /* the answer characteristic */
    write_to("2,3", "4821 START"); run(50);                                /* another service */
    say("\r\n+WRITE:0,1,3,1,10,4821 START\r\n"); run(50);                  /* a descriptor */
    say("\r\n+WRITE:0,1,3,,9,4821 START\r\n"); run(50);                    /* the length disagrees */
    say("\r\n+WRITE:0,1,3,,11,4821 START\x01\r\n"); run(50);               /* a control character */
    say("\r\n+WRITE:0,1,3,,0,\r\n"); run(50);                              /* nothing */
    say("\r\n+WRITE:garbage\r\n"); run(50);
    CHECK(n_exec == before && E.st.ignored == ign + 7);

    /* ---- a failed outgoing connection is not a client ---- */
    uint32_t conns = E.st.connects;
    say("\r\n+BLECONN:0,-1\r\n"); run(50);
    CHECK(E.st.connects == conns);

    /* ---- disconnect: advertising again ---- */
    int advs = M.adv_starts;
    say("\r\n+BLEDISCONN:0,\"60:51:42:fe:98:aa\"\r\n"); run(100);
    CHECK(E.state == ES_ADVERTISING && M.adv_starts == advs + 1 && E.st.disconnects == 1 && E.conn == -1);

    /* ---- the module restarts by itself ---- */
    M.ncmds = 0;
    say("\r\nready\r\n"); run(300);
    CHECK(E.state == ES_ADVERTISING && M.ncmds == 6 && !strcmp(M.cmds[0], "ATE0") && E.st.init_failures == 1);

    /* ---- no "ready" is printed: AT probes ---- */
    fresh("CTX-GW"); M.print_ready = false;
    esp_start(&E, now);
    run(100 + 6000);
    CHECK(E.state == ES_PROBE || E.state == ES_INIT);
    run(2000);
    CHECK(E.state == ES_ADVERTISING && count_cmd("AT") >= 1);

    /* ---- a failing step: back-off 5 s, then 10 s, reset after success ---- */
    fresh("CTX-GW"); M.bleinit_error = true;
    esp_start(&E, now);
    run(1000);
    CHECK(E.state == ES_BACKOFF && E.st.init_failures == 1 && strstr(E.last_failure, "step 1") && !M.en);
    run(400000);                                                          /* the module keeps failing */
    {
        static const uint32_t wait[] = { 5000, 10000, 20000, 40000, 60000, 60000 };   /* doubling, then the cap */
        for (int k = 0; k < 6; k++) {
            uint32_t gap = M.rise_at[k + 1] - M.rise_at[k];
            CHECK(gap >= wait[k] && gap <= wait[k] + 800);
        }
    }
    M.bleinit_error = false;
    run(70000);
    CHECK(E.state == ES_ADVERTISING && E.backoff_ms == 0);

    /* ---- the module goes silent: three missed health checks ---- */
    connect_client(); run(10);
    M.mute = true;
    run(41000u);                                                          /* two checks missed, the third cannot be done yet */
    CHECK(M.en && E.st.health_failures == 0 && E.state != ES_BACKOFF);
    run(20000u + 8000u);
    CHECK(E.st.health_failures == 1 && !M.en);
    M.mute = false;
    run(30000);
    CHECK(E.state == ES_ADVERTISING);

    /* ---- stop ---- */
    esp_stop(&E);
    CHECK(E.state == ES_OFF && !M.en);

    /* ---- the name cannot break the AT line ---- */
    fresh("my\"name\r\nAT+X");
    CHECK(!strcmp(E.name, "my_name__AT_X"));
    fresh("");
    CHECK(!strcmp(E.name, "CTX-GW"));
    fresh("0123456789012345678901234567890");
    CHECK(strlen(E.name) == ESP_NAME_MAX);

    return CHECK_DONE();
}
