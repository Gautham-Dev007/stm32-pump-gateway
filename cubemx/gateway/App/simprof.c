#include "simprof.h"

#include <ctype.h>
#include <string.h>

static bool prefix(const char *s, const char *p) { return p[0] && strncmp(s, p, strlen(p)) == 0; }

void simprof_resolve(const cfg_t *c, const char *iccid, const char *imsi, simprof_t *o)
{
    memset(o, 0, sizeof *o);
    o->known = true;
    if (c->sim_profile == SIM_NORMAL) { o->why = "set by sim.profile"; }
    else if (c->sim_profile == SIM_IOT) { o->iot = true; o->why = "set by sim.profile"; }
    else if (!iccid[0] && !imsi[0]) { o->known = false; o->why = "SIM identity not read yet"; }
    else if (prefix(iccid, c->sim_iot_match) || prefix(imsi, c->sim_iot_match)) { o->iot = true; o->why = "ICCID or IMSI matches sim.iot_match"; }
    else o->why = c->sim_iot_match[0] ? "no match with sim.iot_match" : "sim.iot_match empty: treated as a normal SIM";

    /* SMS and voice: an IoT SIM is often data-only, so the default there is off; sim.sms / sim.voice 1 force on, 2 force off. */
    /* until the SIM identity is known nothing is assumed: SMS and voice stay off (they are used only once the SIM was read) */
    o->sms = c->sim_sms == 1 ? true : c->sim_sms == 2 ? false : (o->known && !o->iot);
    o->voice = c->sim_voice == 1 ? true : c->sim_voice == 2 ? false : (o->known && !o->iot);
    /* payload: IoT SIMs carry a data cap, so compact by default; sim.payload 1 verbose, 2 compact */
    o->compact = c->sim_payload == 1 ? false : c->sim_payload == 2 ? true : o->iot;
    /* keep-alive: below the carrier's NAT idle timeout (sim.nat_s), with 20 % margin, else the MQTT setting */
    uint32_t ka = c->mqtt_keepalive_s;
    if (c->sim_nat_s && o->iot) {
        uint32_t lim = (uint32_t)c->sim_nat_s * 8u / 10u;
        if (lim < 10u) lim = 10u;
        if (lim < ka) ka = lim;
    }
    o->keepalive = (uint16_t)ka;
}

bool simprof_host_allowed(const simprof_t *p, const cfg_t *c, const char *host)
{
    if (!p->iot || !c->sim_whitelist[0]) return true;
    size_t hl = strlen(host);
    const char *s = c->sim_whitelist;
    while (*s) {
        while (*s == ' ' || *s == ',') s++;
        const char *e = s;
        while (*e && *e != ',' && *e != ' ') e++;
        size_t n = (size_t)(e - s);
        if (n == hl && n > 0) {
            size_t i = 0;
            while (i < n && tolower((unsigned char)s[i]) == tolower((unsigned char)host[i])) i++;
            if (i == n) return true;
        }
        s = e;
    }
    return false;
}
