#include <string.h>

#include "check.h"
#include "simprof.h"

static cfg_t c;
static simprof_t p;

static void fresh(void) { memset(&c, 0, sizeof c); c.mqtt_keepalive_s = 120; }
static void res(const char *iccid, const char *imsi) { simprof_resolve(&c, iccid, imsi, &p); }

int main(void)
{
    /* default: auto, nothing configured: a normal SIM with everything on */
    fresh();
    res("8991000000000000000", "404100000000000");
    CHECK(!p.iot && p.sms && p.voice && !p.compact && p.keepalive == 120 && p.known);
    res("", "");
    CHECK(!p.known && !p.iot && !p.sms && !p.voice);             /* identity not read yet: nothing assumed */
    c.sim_sms = 1; res("", "");
    CHECK(p.sms && !p.voice);                                    /* a forced setting still applies */
    c.sim_sms = 0;

    /* override wins over the identity */
    c.sim_profile = SIM_IOT; res("", "");
    CHECK(p.iot && p.known && !p.sms && !p.voice && p.compact);
    c.sim_profile = SIM_NORMAL; strcpy(c.sim_iot_match, "8991"); res("8991000000000000000", "");
    CHECK(!p.iot && p.sms);

    /* auto: prefix of the ICCID or of the IMSI */
    fresh(); strcpy(c.sim_iot_match, "89910");
    res("8991000000000000000", "404100000000000");
    CHECK(p.iot && p.compact && !p.sms && !p.voice);
    res("8991100000000000000", "404100000000000");
    CHECK(!p.iot);
    strcpy(c.sim_iot_match, "40410"); res("8991100000000000000", "404100000000000");
    CHECK(p.iot);
    strcpy(c.sim_iot_match, "4041000000000000"); res("8991100000000000000", "404100000000000");   /* longer than the IMSI */
    CHECK(!p.iot);
    strcpy(c.sim_iot_match, "8991"); res("", "404100000000000");                                  /* only the IMSI known */
    CHECK(!p.iot && p.known);
    res("899100", "");                                                                            /* only the ICCID known */
    CHECK(p.iot);
    strcpy(c.sim_iot_match, ""); res("8991", "4041");                                             /* empty match never matches */
    CHECK(!p.iot);

    /* forced SMS, voice and payload */
    fresh(); c.sim_profile = SIM_IOT; c.sim_sms = 1; c.sim_voice = 1; c.sim_payload = 1; res("", "");
    CHECK(p.iot && p.sms && p.voice && !p.compact);
    fresh(); c.sim_sms = 2; c.sim_voice = 2; c.sim_payload = 2; res("1", "2");
    CHECK(!p.iot && !p.sms && !p.voice && p.compact);

    /* keep-alive: below the NAT timeout with 20 % margin, only on the IoT profile, never above the MQTT setting */
    fresh(); c.sim_profile = SIM_IOT; c.sim_nat_s = 100; res("", "");
    CHECK(p.keepalive == 80);
    c.sim_nat_s = 300; res("", "");
    CHECK(p.keepalive == 120);                                   /* already below */
    c.sim_nat_s = 11; res("", "");
    CHECK(p.keepalive == 10);                                    /* floor of 10 s */
    c.sim_nat_s = 0; res("", "");
    CHECK(p.keepalive == 120);                                   /* unknown */
    c.sim_profile = SIM_NORMAL; c.sim_nat_s = 100; res("", "");
    CHECK(p.keepalive == 120);                                   /* not applied to a normal SIM */

    /* whitelist */
    fresh(); c.sim_profile = SIM_IOT; res("", "");
    CHECK(simprof_host_allowed(&p, &c, "broker.hivemq.com"));   /* empty list: any */
    strcpy(c.sim_whitelist, "mqtt.example.net,10.0.0.5");
    CHECK(simprof_host_allowed(&p, &c, "mqtt.example.net") && simprof_host_allowed(&p, &c, "10.0.0.5"));
    CHECK(simprof_host_allowed(&p, &c, "MQTT.Example.NET"));
    CHECK(!simprof_host_allowed(&p, &c, "broker.hivemq.com") && !simprof_host_allowed(&p, &c, "mqtt.example") && !simprof_host_allowed(&p, &c, "mqtt.example.net.evil"));
    CHECK(!simprof_host_allowed(&p, &c, "10.0.0.50") && !simprof_host_allowed(&p, &c, "") && !simprof_host_allowed(&p, &c, "example.net"));
    strcpy(c.sim_whitelist, " a.b , c.d ,,e.f");
    CHECK(simprof_host_allowed(&p, &c, "a.b") && simprof_host_allowed(&p, &c, "c.d") && simprof_host_allowed(&p, &c, "e.f") && !simprof_host_allowed(&p, &c, "a"));
    strcpy(c.sim_whitelist, "Mqtt.Example.NET");                  /* the list is case-insensitive too */
    CHECK(simprof_host_allowed(&p, &c, "mqtt.example.net") && simprof_host_allowed(&p, &c, "MQTT.EXAMPLE.NET"));
    c.sim_profile = SIM_NORMAL; res("", "");
    CHECK(simprof_host_allowed(&p, &c, "anything"));            /* the list applies to the IoT profile only */
    return CHECK_DONE();
}
