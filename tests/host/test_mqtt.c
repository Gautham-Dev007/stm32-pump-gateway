#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "at.h"
#include "check.h"
#include "mqtt.h"
#include "sha256.h"

static uint32_t T;
static at_t at;
static mqtt_t mq;
static mqtt_cfg_t cfg;
static bool modem_online;
static char imei[20];
static char user[24], pass[24], key[32], host[48];

/* ---------------------------------------------------------------- fake module */
typedef struct { uint32_t at; char text[400]; } urc_t;
static urc_t urcs[32];
static int nurcs;
static char log_cmds[128][160];
static int nlog;
static char buf[600];
static size_t blen;
static bool in_prompt;
static size_t prompt_need;
static char prompt_cmd[200];
static char will_topic[64], will_data[300];
static struct { char topic[80]; char payload[300]; int retain, qos; } broker[64];
static int nbroker;
static const char *cfg_fail_cmd;   /* every QMTCFG containing this text is answered with ERROR */
static int open_result, conn_ret, conn_result, sub_result;   /* result codes the module reports */
static int pub_results[16], npub_results, pub_idx;                            /* scripted results per publish; default 0 */
static bool pub_error;                                                         /* answer QMTPUBEX with ERROR instead of the prompt */
static int pub_error_count;
static bool prompt_with_space;
static int stray_pub_result = -1;   /* >= 0: a result for ANOTHER message id arrives before the real one */
static int status_len;               /* > 0: the status callback claims this many bytes (more than fit) */
static uint32_t open_delay;
static int cfg_calls;
static int resets;

static void feed_str(const char *s) { for (; *s; s++) at_rx(&at, (uint8_t)*s, T); }
static void rsp(const char *body) { char t[500]; snprintf(t, sizeof t, "\r\n%s\r\n", body); feed_str(t); }
static void sched(uint32_t delay, const char *text) { if (nurcs < 32) { urcs[nurcs].at = T + delay; snprintf(urcs[nurcs].text, sizeof urcs[nurcs].text, "%s", text); nurcs++; } }
static void inject_now(const char *text) { rsp(text); }

static void command(const char *c)
{
    if (nlog < 128) snprintf(log_cmds[nlog++], 160, "%.159s", c);
    int idx, id, q, r, len;
    char topic[80];
    if (!strncmp(c, "AT+QMTCFG=\"willex\"", 18)) {
        cfg_calls++;
        if (sscanf(c, "AT+QMTCFG=\"willex\",0,1,1,1,\"%79[^\"]\",%d", topic, &len) == 2) {
            snprintf(will_topic, sizeof will_topic, "%.63s", topic);
            prompt_need = (size_t)len; in_prompt = true; blen = 0; snprintf(prompt_cmd, sizeof prompt_cmd, "willex");
            feed_str(prompt_with_space ? "\r\n> " : "\r\n>");
        } else rsp("ERROR");
        return;
    }
    if (!strncmp(c, "AT+QMTCFG=", 10)) {
        cfg_calls++;
        if (cfg_fail_cmd && strstr(c, cfg_fail_cmd)) rsp("ERROR"); else rsp("OK");
        return;
    }
    if (!strncmp(c, "AT+QMTOPEN=", 11)) { rsp("OK"); char t[40]; snprintf(t, sizeof t, "+QMTOPEN: 0,%d", open_result); sched(open_delay, t); return; }
    if (!strncmp(c, "AT+QMTCONN=", 11)) { rsp("OK"); char t[40]; snprintf(t, sizeof t, "+QMTCONN: 0,%d,%d", conn_result, conn_ret); sched(300, t); return; }
    if (sscanf(c, "AT+QMTSUB=0,%d,\"%79[^\"]\",%d", &id, topic, &q) == 3) { rsp("OK"); char t[80]; snprintf(t, sizeof t, "+QMTSUB: 0,%d,%d,%d", id, sub_result, q); sched(300, t); return; }
    if (sscanf(c, "AT+QMTPUBEX=0,%d,%d,%d,\"%79[^\"]\",%d", &id, &q, &r, topic, &len) == 5) {
        if (pub_error && pub_error_count > 0) { pub_error_count--; rsp("ERROR"); return; }
        snprintf(prompt_cmd, sizeof prompt_cmd, "%s", c);
        prompt_need = (size_t)len; in_prompt = true; blen = 0;
        feed_str(prompt_with_space ? "\r\n> " : "\r\n>");
        return;
    }
    if (!strcmp(c, "AT+QMTCLOSE=0")) { rsp("OK"); sched(200, "+QMTCLOSE: 0,0"); return; }
    if (!strcmp(c, "AT+QMTDISC=0")) { rsp("OK"); sched(200, "+QMTDISC: 0,0"); return; }
    rsp("ERROR"); (void)idx;
}

static size_t modem_write(const void *d, size_t n, void *c)
{
    (void)c;
    const char *p = d;
    for (size_t i = 0; i < n; i++) {
        if (in_prompt) {
            buf[blen++] = p[i];
            if (blen == prompt_need) {
                buf[blen] = 0;
                in_prompt = false;
                if (!strcmp(prompt_cmd, "willex")) { snprintf(will_data, sizeof will_data, "%.299s", buf); rsp("OK"); }
                else {
                    int id, q, r, len; char topic[80];
                    sscanf(prompt_cmd, "AT+QMTPUBEX=0,%d,%d,%d,\"%79[^\"]\",%d", &id, &q, &r, topic, &len);
                    rsp("OK");
                    int res = pub_idx < npub_results ? pub_results[pub_idx++] : 0;
                    if (res == 0 && nbroker < 64) {
                        snprintf(broker[nbroker].topic, 80, "%s", topic);
                        snprintf(broker[nbroker].payload, 300, "%.299s", buf);
                        broker[nbroker].retain = r; broker[nbroker].qos = q; nbroker++;
                    }
                    char t[60];
                    if (res == 1) { snprintf(t, sizeof t, "+QMTPUBEX: 0,%d,1,1", id); sched(200, t); snprintf(t, sizeof t, "+QMTPUBEX: 0,%d,0", id); sched(800, t);
                                    if (nbroker < 64) { snprintf(broker[nbroker].topic, 80, "%s", topic); snprintf(broker[nbroker].payload, 300, "%.299s", buf); broker[nbroker].retain = r; broker[nbroker].qos = q; nbroker++; } }
                    else { if (stray_pub_result >= 0) { snprintf(t, sizeof t, "+QMTPUBEX: 0,%d,%d", id + 7, stray_pub_result); sched(100, t); } snprintf(t, sizeof t, "+QMTPUBEX: 0,%d,%d", id, res); sched(200, t); }
                }
                blen = 0;
            }
        } else if (p[i] == '\r') {
            buf[blen] = 0; blen = 0; command(buf);
        } else if (blen < sizeof buf - 1) buf[blen++] = p[i];
    }
    return n;
}

/* ---------------------------------------------------------------- callbacks */
static int exec_n;
static char exec_log[8][96];
static int ctr_stored; static uint32_t stored_ctr; static bool store_ok;
static int data_resets;
static bool online_cb(void *c) { (void)c; return modem_online; }
static size_t status_cb(char *o, size_t n, void *c) { (void)c; size_t r = (size_t)snprintf(o, n, "{\"state\":\"online\"}"); return status_len > 0 ? (size_t)status_len : r; }
static bool store_cb(uint32_t v, void *c) { (void)c; ctr_stored++; if (store_ok) stored_ctr = v; return store_ok; }
static void reset_cb(void *c) { (void)c; data_resets++; }
static int exec_cb(const char *line, char *out, size_t n, void *c)
{
    (void)c;
    if (exec_n < 8) snprintf(exec_log[exec_n++], 96, "%s", line);
    if (!strncmp(line, "motor start", 11)) { snprintf(out, n, "motor started"); return 0; }
    snprintf(out, n, "done");
    return 0;
}
static size_t rstatus_cb(char *o, size_t n, void *c) { (void)c; return (size_t)snprintf(o, n, "RUNNING"); }
static void urc_cb(const char *l, void *c) { mqtt_on_urc(c, l); }

static void run_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i += 10) {
        T += 10;
        for (int k = 0; k < nurcs; k++) {
            if (urcs[k].at <= T) { char t[400]; snprintf(t, sizeof t, "%s", urcs[k].text); memmove(&urcs[k], &urcs[k + 1], (size_t)(nurcs - k - 1) * sizeof urcs[0]); nurcs--; k--; rsp(t); }
        }
        at_poll(&at, T);
        mqtt_poll(&mq, T);
    }
}

static void fresh(void)
{
    nurcs = 0; nlog = 0; nbroker = 0; blen = 0; in_prompt = false; will_topic[0] = will_data[0] = 0;
    open_result = 0; conn_ret = 0; conn_result = 0; sub_result = 0; cfg_fail_cmd = NULL; npub_results = 0; pub_idx = 0; pub_error = false; pub_error_count = 0;
    prompt_with_space = false; stray_pub_result = -1; status_len = 0; open_delay = 500; cfg_calls = 0; exec_n = 0; ctr_stored = 0; stored_ctr = 0; store_ok = true; data_resets = 0; resets = 0;
    modem_online = true;
    snprintf(imei, sizeof imei, "866000000000017");
    snprintf(host, sizeof host, "broker.example.org");
    user[0] = pass[0] = 0;
    snprintf(key, sizeof key, "s3cret-key");
    cfg = (mqtt_cfg_t){ .enable = true, .host = host, .port = 1883, .user = user, .pass = pass, .key = key, .keepalive = 120, .cmd_ctr = 0 };
    at_init(&at, modem_write, NULL);
    rcmd_env_t env = { .exec = exec_cb, .status = rstatus_cb, .ctx = NULL };
    mqtt_init(&mq, &at, &cfg, imei, online_cb, status_cb, &env, store_cb, reset_cb, NULL);
    at_add_urc(&at, "+QMT", urc_cb, &mq);
    T = 100000;
}

static int count_cmd(const char *prefix) { int n = 0; for (int i = 0; i < nlog; i++) if (!strncmp(log_cmds[i], prefix, strlen(prefix))) n++; return n; }

static void signed_cmd(char *out, size_t n, unsigned ctr, const char *k, const char *cmd)
{
    char msg[200], hex[65];
    uint8_t mac[32];
    snprintf(msg, sizeof msg, "%u %s", ctr, cmd);
    hmac_sha256(k, strlen(k), msg, strlen(msg), mac);
    hex_encode(mac, 32, hex);
    snprintf(out, n, "%u %s %s", ctr, hex, cmd);
}
static void recv_urc(const char *payload)
{
    char t[420];
    snprintf(t, sizeof t, "+QMTRECV: 0,0,\"ctx/866000000000017/cmd\",%u,\"%s\"", (unsigned)strlen(payload), payload);
    inject_now(t);
}

int main(void)
{
    /* ---- connect sequence, exactly as the note describes it */
    fresh();
    run_ms(5000);
    CHECK(mqtt_connected(&mq));
    const char *expect[] = {
        "AT+QMTCFG=\"version\",0,4", "AT+QMTCFG=\"pdpcid\",0,1", "AT+QMTCFG=\"ssl\",0,0", "AT+QMTCFG=\"keepalive\",0,120", "AT+QMTCFG=\"session\",0,1",
        "AT+QMTCFG=\"timeout\",0,5,3,0", "AT+QMTCFG=\"recv/mode\",0,0,1", "AT+QMTCFG=\"send/mode\",0,0", "AT+QMTCFG=\"dataformat\",0,0,0",
        "AT+QMTCFG=\"willex\",0,1,1,1,\"ctx/866000000000017/status\",19", "AT+QMTOPEN=0,\"broker.example.org\",1883", "AT+QMTCONN=0,\"ctx-866000000000017\"",
        "AT+QMTSUB=0,1,\"ctx/866000000000017/cmd\",1",
    };
    bool seq_ok = nlog >= 13;
    for (int i = 0; i < 13 && seq_ok; i++) if (strcmp(log_cmds[i], expect[i])) { seq_ok = false; printf("cmd %d: %s\n", i, log_cmds[i]); }
    CHECK(seq_ok);
    CHECK(!strcmp(will_topic, "ctx/866000000000017/status") && !strcmp(will_data, "{\"state\":\"offline\"}"));
    run_ms(2000);
    CHECK(nbroker == 1 && !strcmp(broker[0].topic, "ctx/866000000000017/status") && broker[0].retain == 1 && broker[0].qos == 1
          && !strcmp(broker[0].payload, "{\"state\":\"online\"}"));   /* the retained online status goes out first */

    /* ---- publish */
    CHECK(mqtt_publish(&mq, "telemetry", "{\"v\":415.2}", false, 0, T) == 0);
    run_ms(2000);
    CHECK(nbroker == 2 && !strcmp(broker[1].topic, "ctx/866000000000017/telemetry") && !strcmp(broker[1].payload, "{\"v\":415.2}") && broker[1].retain == 0);
    CHECK(mq.n == 0 && mq.st.published == 2);
    CHECK(strstr(log_cmds[nlog - 1], "AT+QMTPUBEX=0,") && strstr(log_cmds[nlog - 1], ",1,0,\"ctx/866000000000017/telemetry\",11"));
    /* message ids count up and wrap from 65535 to 1 (0 is not allowed for QoS 1) */
    mq.msgid = 65534;
    mqtt_publish(&mq, "events", "a", false, 1, T); run_ms(1500);
    mqtt_publish(&mq, "events", "b", false, 1, T); run_ms(1500);
    mqtt_publish(&mq, "events", "c", false, 1, T); run_ms(1500);
    CHECK(strstr(log_cmds[nlog - 3], "AT+QMTPUBEX=0,65535,") && strstr(log_cmds[nlog - 2], "AT+QMTPUBEX=0,1,") && strstr(log_cmds[nlog - 1], "AT+QMTPUBEX=0,2,"));
    /* payload limits and bad arguments */
    char big[MQTT_PAYLOAD_MAX + 2];
    memset(big, 'x', sizeof big); big[MQTT_PAYLOAD_MAX] = 0;
    CHECK(mqtt_publish(&mq, "telemetry", big, false, 0, T) == 0);
    big[MQTT_PAYLOAD_MAX] = 'x'; big[MQTT_PAYLOAD_MAX + 1] = 0;
    CHECK(mqtt_publish(&mq, "telemetry", big, false, 0, T) == -1 && mqtt_publish(&mq, "", "x", false, 0, T) == -1 && mqtt_publish(&mq, NULL, "x", false, 0, T) == -1);
    run_ms(3000);
    CHECK(nbroker == 6 && strlen(broker[5].payload) == MQTT_PAYLOAD_MAX);

    /* ---- the prompt with a space after ">" works as well */
    fresh();
    prompt_with_space = true;
    run_ms(6000);
    mqtt_publish(&mq, "telemetry", "{\"a\":1}", false, 0, T);
    run_ms(2000);
    CHECK(mqtt_connected(&mq) && nbroker == 2 && !strcmp(broker[1].payload, "{\"a\":1}") && at.stats.timeouts == 0);

    /* ---- store and forward: data collected while the modem is offline is sent in order after the connect */
    fresh();
    modem_online = false;
    for (int i = 0; i < 5; i++) { char p[40]; snprintf(p, sizeof p, "{\"n\":%d}", i); CHECK(mqtt_publish(&mq, "telemetry", p, false, 0, T) == 0); run_ms(1000); }
    CHECK(nlog == 0 && mq.n == 5);
    modem_online = true;
    run_ms(15000);
    CHECK(mqtt_connected(&mq) && nbroker == 6 && !strcmp(broker[0].topic, "ctx/866000000000017/status"));
    bool order = true;
    for (int i = 0; i < 5; i++) { char p[40]; snprintf(p, sizeof p, "{\"n\":%d}", i); if (strcmp(broker[1 + i].payload, p)) order = false; }
    CHECK(order);

    /* ---- the link drops: the queue keeps the data, the connection is configured and opened again, everything arrives */
    fresh();
    run_ms(8000);
    int cfg0 = count_cmd("AT+QMTCFG");
    inject_now("+QMTSTAT: 0,1");
    run_ms(100);
    CHECK(!mqtt_connected(&mq) && mq.st.link_lost == 1);
    mqtt_publish(&mq, "telemetry", "{\"n\":1}", false, 0, T);
    mqtt_publish(&mq, "telemetry", "{\"n\":2}", false, 0, T);
    run_ms(3000);
    CHECK(mq.n >= 2 && nbroker == 1);          /* still waiting (back-off 5 s) */
    run_ms(12000);
    CHECK(mqtt_connected(&mq) && count_cmd("AT+QMTCFG") == 2 * cfg0 && count_cmd("AT+QMTOPEN") == 2);
    run_ms(4000);
    CHECK(nbroker == 4 && !strcmp(broker[2].payload, "{\"n\":1}") && !strcmp(broker[3].payload, "{\"n\":2}"));
    CHECK(!strcmp(broker[1].topic, "ctx/866000000000017/status"));   /* a new online status after every connect */

    /* ---- QMTSTAT 2 (PINGREQ timeout): the data context is activated again before the reopen */
    fresh();
    run_ms(8000);
    inject_now("+QMTSTAT: 0,2");
    run_ms(1000);
    CHECK(data_resets == 0);
    run_ms(15000);
    CHECK(data_resets == 1);
    /* +QMTPING with result 1 is the same condition */
    fresh();
    run_ms(8000);
    inject_now("+QMTPING: 0,1");
    run_ms(20000);
    CHECK(data_resets == 1 && mq.st.link_lost == 1);

    /* ---- failures while connecting: result codes of the note, close, back-off that doubles (5, 10, 20 s) */
    fresh();
    open_result = 5;
    run_ms(2000);
    CHECK(mq.st.connect_fail == 1 && !strcmp(mq.last_error, "QMTOPEN result 5") && count_cmd("AT+QMTCLOSE=0") == 1);
    run_ms(4000);
    CHECK(count_cmd("AT+QMTOPEN") == 1);                  /* 5 s back-off not over */
    run_ms(8000);
    CHECK(count_cmd("AT+QMTOPEN") == 2);
    run_ms(2500);
    CHECK(count_cmd("AT+QMTOPEN") == 2);                  /* the second back-off is 10 s */
    run_ms(3000);
    CHECK(count_cmd("AT+QMTOPEN") == 3);
    open_result = 0;
    run_ms(40000);
    CHECK(mqtt_connected(&mq));                           /* and it recovers when the network is back */
    /* the back-off is reset by a good connection: the next failure waits 5 s again */
    inject_now("+QMTSTAT: 0,1");
    open_result = 3;
    run_ms(6500);
    CHECK(count_cmd("AT+QMTOPEN") >= 5);

    fresh();
    conn_ret = 4;
    run_ms(3000);
    CHECK(!strcmp(mq.last_error, "broker refused: bad user name or password"));
    fresh();
    conn_ret = 5;
    run_ms(3000);
    CHECK(!strcmp(mq.last_error, "broker refused: not authorized"));
    fresh();
    snprintf(user, sizeof user, "dev");
    snprintf(pass, sizeof pass, "pw,1");
    run_ms(4000);
    CHECK(count_cmd("AT+QMTCONN=0,\"ctx-866000000000017\",\"dev\",\"pw,1\"") == 1);
    fresh();
    sub_result = 2;
    run_ms(3000);
    CHECK(!strcmp(mq.last_error, "QMTSUB failed"));
    fresh();
    cfg_fail_cmd = "\"ssl\"";   /* an essential QMTCFG is refused: three tries, then back-off */
    run_ms(4000);
    CHECK(!mqtt_connected(&mq) && mq.st.connect_fail >= 1 && !strcmp(mq.last_error, "QMTCFG rejected") && count_cmd("AT+QMTCFG=\"ssl\"") == 3);
    fresh();
    cfg_fail_cmd = "send/mode";   /* the optional ones may be missing: carry on */
    run_ms(8000);
    CHECK(mqtt_connected(&mq));
    fresh();
    cfg_fail_cmd = "dataformat";
    run_ms(8000);
    CHECK(mqtt_connected(&mq));
    fresh();
    open_delay = 130000;   /* the module never answers: timeout after 125 s */
    run_ms(60000);
    CHECK(mq.state == MQ_OPEN_WAIT);
    run_ms(70000);
    CHECK(mq.st.connect_fail >= 1 && !strcmp(mq.last_error, "QMTOPEN timed out"));

    /* ---- publish problems */
    fresh();
    run_ms(8000);
    pub_results[0] = 1; npub_results = 1;                  /* retransmission, then done */
    mqtt_publish(&mq, "telemetry", "{\"r\":1}", false, 0, T);
    run_ms(3000);
    CHECK(mq.n == 0 && mq.st.published == 2 && nbroker == 2);
    pub_idx = 0; pub_results[0] = 2; npub_results = 1;     /* failed: reconnect, the message is still there and is sent again */
    mqtt_publish(&mq, "telemetry", "{\"r\":2}", false, 0, T);
    run_ms(3000);
    CHECK(!mqtt_connected(&mq) && mq.n >= 1 && !strcmp(mq.q[0].payload, "{\"r\":2}"));
    run_ms(25000);
    CHECK(mqtt_connected(&mq));
    run_ms(5000);
    CHECK(mq.n == 0 && nbroker == 4 && !strcmp(broker[nbroker - 1].payload, "{\"r\":2}"));
    fresh();
    run_ms(8000);
    pub_error = true; pub_error_count = 3;                 /* ERROR three times: the connection is rebuilt */
    mqtt_publish(&mq, "telemetry", "{\"e\":1}", false, 0, T);
    run_ms(15000);
    CHECK(mq.st.publish_failed == 3 && mq.st.link_lost >= 1);
    run_ms(25000);
    CHECK(mqtt_connected(&mq) && mq.n == 0 && !strcmp(broker[nbroker - 1].payload, "{\"e\":1}"));

    /* bytes counted only when the module confirms */
    fresh();
    run_ms(8000);
    { uint32_t b0 = mq.st.bytes_published; mqtt_publish(&mq, "telemetry", "12345678", false, 0, T); run_ms(3000); CHECK(mq.st.bytes_published == b0 + 8u); }
    /* a result for another message id is not ours: it must neither end nor fail the publish in flight */
    fresh();
    run_ms(8000);
    stray_pub_result = 2;
    mqtt_publish(&mq, "telemetry", "{\"s\":1}", false, 0, T);
    run_ms(3000);
    CHECK(mq.st.published == 2 && mq.st.link_lost == 0 && mqtt_connected(&mq) && !strcmp(broker[nbroker - 1].payload, "{\"s\":1}"));
    /* a status text longer than the message limit is not queued (and does not overflow) */
    fresh();
    status_len = 500;
    run_ms(8000);
    CHECK(mqtt_connected(&mq) && nbroker == 0 && mq.n == 0);

    /* ---- queue limit: the oldest telemetry goes first, events and status stay */
    fresh();
    modem_online = false;
    mqtt_publish(&mq, "events", "{\"e\":0}", false, 1, T);
    for (int i = 0; i < MQTT_QUEUE + 5; i++) { char p[40]; snprintf(p, sizeof p, "{\"n\":%d}", i); mqtt_publish(&mq, "telemetry", p, false, 0, T); }
    CHECK(mq.n == MQTT_QUEUE && mq.st.dropped == 6);
    CHECK(!strcmp(mq.q[0].suffix, "events") && !strcmp(mq.q[1].payload, "{\"n\":6}") && !strcmp(mq.q[MQTT_QUEUE - 1].payload, "{\"n\":28}"));
    for (int i = 0; i < MQTT_QUEUE; i++) mqtt_publish(&mq, "events", "{\"x\":1}", false, 1, T);   /* only events now: the oldest event makes room */
    CHECK(mq.n == MQTT_QUEUE);
    int tele = 0; for (int i = 0; i < mq.n; i++) tele += !strcmp(mq.q[i].suffix, "telemetry");
    CHECK(tele == 0);
    mqtt_publish(&mq, "telemetry", "{\"t\":1}", false, 0, T);   /* telemetry is not worth an event */
    tele = 0; for (int i = 0; i < mq.n; i++) tele += !strcmp(mq.q[i].suffix, "telemetry");
    CHECK(tele == 0 && mq.n == MQTT_QUEUE);

    /* ---- disabled, bad settings */
    fresh();
    cfg.enable = false;
    CHECK(mqtt_publish(&mq, "telemetry", "x", false, 0, T) == -2);
    run_ms(2000);
    CHECK(nlog == 0 && mq.state == MQ_IDLE);
    cfg.enable = true;
    run_ms(8000);
    CHECK(mqtt_connected(&mq));
    cfg.enable = false;
    run_ms(100);
    CHECK(mq.state == MQ_IDLE);
    fresh();
    snprintf(host, sizeof host, "evil\",1883\r\nAT+CFUN=0\r\n");
    run_ms(2000);
    CHECK(nlog == 0 && mq.st.bad_config == 1);
    fresh();
    imei[0] = 0;                                            /* IMEI not known yet: no connection, no topic */
    run_ms(2000);
    CHECK(nlog == 0 && mq.state == MQ_IDLE);

    /* ---- downlink commands */
    fresh();
    run_ms(8000);
    char p[300];
    signed_cmd(p, sizeof p, 1, key, "START");
    recv_urc(p);
    run_ms(2000);
    CHECK(exec_n == 1 && !strcmp(exec_log[0], "motor start") && stored_ctr == 1 && ctr_stored == 1 && mq.st.cmd_ok == 1);
    CHECK(nbroker >= 2 && !strcmp(broker[nbroker - 1].topic, "ctx/866000000000017/cmd/resp") && !strcmp(broker[nbroker - 1].payload, "ctr=1 OK: motor started"));
    /* the same message again (replay) and an older counter: nothing happens, no reply */
    int nb = nbroker;
    recv_urc(p); run_ms(2000);
    signed_cmd(p, sizeof p, 1, key, "STOP"); recv_urc(p); run_ms(2000);
    CHECK(exec_n == 1 && mq.st.cmd_replay == 2 && nbroker == nb);
    /* a counter that is higher but not by one is fine (a lost message does not block the channel) */
    signed_cmd(p, sizeof p, 40, key, "STATUS"); recv_urc(p); run_ms(2000);
    CHECK(mq.st.cmd_ok == 2 && !strcmp(broker[nbroker - 1].payload, "ctr=40 RUNNING"));
    /* wrong key, changed command, changed counter */
    signed_cmd(p, sizeof p, 50, "other-key", "START"); recv_urc(p); run_ms(1500);
    signed_cmd(p, sizeof p, 51, key, "START"); char *q = strstr(p, "START"); memcpy(q, "STOP ", 5); recv_urc(p); run_ms(1500);
    signed_cmd(p, sizeof p, 52, key, "START"); p[0] = '9'; p[1] = '9'; recv_urc(p); run_ms(1500);
    CHECK(mq.st.cmd_bad_auth == 3 && mq.st.cmd_ok == 2);
    /* a bad signature does not use up the counter */
    signed_cmd(p, sizeof p, 41, key, "STATUS"); recv_urc(p); run_ms(1500);
    CHECK(mq.st.cmd_ok == 3);
    /* format errors */
    recv_urc("hello"); run_ms(300); recv_urc("5 nothex START"); run_ms(300); recv_urc("0 aaaa START"); run_ms(300); recv_urc("99999999999 00 START");
    run_ms(2000);
    CHECK(mq.st.cmd_bad_format == 4);
    /* settings that are not remotely changeable */
    signed_cmd(p, sizeof p, 60, key, "SET mqtt.host evil.example"); recv_urc(p); run_ms(1500);
    CHECK(!strcmp(broker[nbroker - 1].payload, "ctr=60 ERR not allowed by remote command") && mq.st.cmd_refused == 1);
    signed_cmd(p, sizeof p, 61, key, "SET sms.pin 0000"); recv_urc(p); run_ms(1500);
    CHECK(!strcmp(broker[nbroker - 1].payload, "ctr=61 ERR not allowed by remote command"));
    /* a payload with quotes and commas (a command value) is delivered whole */
    /* payload length that does not match what arrived: dropped */
    inject_now("+QMTRECV: 0,0,\"ctx/866000000000017/cmd\",99,\"1 abc START\"");
    inject_now("+QMTRECV: 0,0,\"ctx/866000000000017/other\",5,\"hello\"");
    inject_now("+QMTRECV: 0,3");
    run_ms(1500);
    CHECK(mq.st.recv_other == 3);
    /* the counter cannot be stored: the command is not executed */
    store_ok = false;
    int ex = exec_n;
    signed_cmd(p, sizeof p, 70, key, "START"); recv_urc(p); run_ms(1500);
    CHECK(exec_n == ex && mq.st.cmd_refused == 3);
    store_ok = true;
    /* the stored counter in the settings is the floor after a restart */
    cfg.cmd_ctr = 100;
    signed_cmd(p, sizeof p, 99, key, "START"); recv_urc(p); run_ms(1500);
    CHECK(exec_n == ex);
    signed_cmd(p, sizeof p, 101, key, "START"); recv_urc(p); run_ms(1500);
    CHECK(exec_n == ex + 1);
    /* no key: downlink is off (and nothing is subscribed) */
    fresh();
    key[0] = 0;
    run_ms(8000);
    CHECK(mqtt_connected(&mq) && count_cmd("AT+QMTSUB") == 0);
    signed_cmd(p, sizeof p, 1, "", "START"); recv_urc(p); run_ms(1500);
    CHECK(exec_n == 0 && mq.st.cmd_disabled == 1);
    /* a flood of commands while one is pending: dropped and counted, the pending one still runs */
    fresh();
    run_ms(8000);
    signed_cmd(p, sizeof p, 1, key, "STATUS");
    recv_urc(p); recv_urc(p); recv_urc(p);
    run_ms(2000);
    CHECK(mq.st.recv_dropped == 2 && mq.st.cmd_ok == 1);
    /* a response that cannot be queued does not break anything */

    /* ---- telemetry slots: seconds of the day / period */
    CHECK(mqtt_slot("2026-12-06 00:00:00", 300) == 0 && mqtt_slot("2026-12-06 00:04:59", 300) == 0 && mqtt_slot("2026-12-06 00:05:00", 300) == 1);
    CHECK(mqtt_slot("2026-12-06 10:04:59", 300) == 120 && mqtt_slot("2026-12-06 10:05:00", 300) == 121 && mqtt_slot("2026-12-06 23:59:59", 300) == 287);
    CHECK(mqtt_slot("2026-12-06 10:00:09", 10) == 3600 && mqtt_slot("2026-12-06 10:00:10", 10) == 3601);
    CHECK(mqtt_slot("2026-12-06 00:00:20", 7) == 2 && mqtt_slot("2026-12-06 23:59:59", 7) == 12342);
    CHECK(mqtt_slot("2026-12-06 24:00:00", 300) == -1 && mqtt_slot("2026-12-06 25:00:00", 300) == -1 && mqtt_slot("2026-12-06 10:61:00", 300) == -1 && mqtt_slot("2026-12-06 10:00:61", 300) == -1);
    CHECK(mqtt_slot("garbage", 300) == -1 && mqtt_slot("", 300) == -1 && mqtt_slot(NULL, 300) == -1 && mqtt_slot("2026-12-06 10:00:00", 0) == -1);
    CHECK(mqtt_slot("2026/12/06 10:00:00", 300) == -1 && mqtt_slot("2026-12-06T10:00:00", 300) == -1 && mqtt_slot("2026-12-06 1a:00:00", 300) == -1);
    return CHECK_DONE();
}
