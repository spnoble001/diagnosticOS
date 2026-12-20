#include "telemetry.h"
#include "output.h"
#include <inttypes.h>
#include <stdio.h>

const char *phase_name(enum phase phase)
{
    static const char *names[] = {"idle","ramp","load","cooldown"};
    return names[phase];
}

struct telemetry_sample empty_sample(enum phase phase, uint64_t ms)
{
    return (struct telemetry_sample){
        .ms = ms, .phase = phase, .temp = NO_VALUE, .mhz = NO_VALUE,
        .package_mw = NO_VALUE, .fan = NO_VALUE, .ac = NO_VALUE,
        .battery_mw = NO_VALUE, .battery_mv = NO_VALUE, .adapter_mw = NO_VALUE,
        .package_event = NO_VALUE, .core_event = NO_VALUE, .rate = NO_VALUE
    };
}

void trace_add(struct telemetry *t, struct telemetry_sample s)
{
    if (t->count == TRACE_CAP) { t->incomplete = true; return; }
    if (!t->count) {
        t->last_ac = -1;
        t->first_throttle_ms = t->heat_rate = t->cool_rate = NO_VALUE;
    }
    if (s.ac == NO_VALUE) t->ac_gap = true;
    else {
        if (t->last_ac >= 0 && t->last_ac != s.ac) ++t->transitions;
        t->last_ac = (int)s.ac;
    }
    if (s.temp == NO_VALUE) t->missing_temp = true;
    if (s.phase == LOAD && s.ac == 1 && s.battery_mw != NO_VALUE && s.battery_mw < 0) {
        if (++t->discharge_run > t->longest_run) t->longest_run = t->discharge_run;
    } else t->discharge_run = 0;
    if (s.package_event != NO_VALUE) t->package_seen = true;
    if (s.core_event != NO_VALUE) t->core_seen = true;
    if (s.package_event > 0) ++t->package_intervals;
    if (s.core_event > 0) ++t->core_intervals;
    if ((s.package_event > 0 || s.core_event > 0) && t->first_throttle_ms == NO_VALUE)
        t->first_throttle_ms = (int64_t)s.ms;
    t->samples[t->count++] = s;
}

bool trace_warning(const struct telemetry *t)
{
    return t->transitions || t->longest_run >= 3;
}

static int64_t slope(const struct telemetry_sample *a, const struct telemetry_sample *b)
{
    if (!a || !b || b->ms <= a->ms || a->temp == NO_VALUE || b->temp == NO_VALUE)
        return NO_VALUE;
    return (b->temp - a->temp) * 1000 / (int64_t)(b->ms - a->ms);
}

static const char *number(char buf[32], int64_t n)
{
    if (n == NO_VALUE) return "N/A";
    snprintf(buf, 32, "%" PRId64, n);
    return buf;
}

void trace_finish(struct telemetry *t)
{
    const struct telemetry_sample *idle = NULL, *load = NULL, *cool = NULL;
    char a[32], b[32], c[32], d[32];
    for (unsigned i = 0; i < t->count; i++) {
        const struct telemetry_sample *s = &t->samples[i];
        if (s->phase == IDLE) idle = s;
        if (s->phase == LOAD) load = s;
        if (s->phase == COOL) cool = s;
        if (i + 1 == t->count || t->samples[i+1].phase != s->phase) {
            report("%s end | t=%" PRIu64 " ms CPU=%s mC CPU0=%s MHz fan=%s RPM battery=%s mW\n",
                   phase_name(s->phase), s->ms, number(a,s->temp), number(b,s->mhz),
                   number(c,s->fan), number(d,s->battery_mw));
            report("Power | AC=%s adapter=%s mW package=%s mW battery=%s mV\n",
                   s->ac==NO_VALUE?"N/A":s->ac?"online":"offline",
                   number(a,s->adapter_mw),number(b,s->package_mw),number(c,s->battery_mv));
        }
    }
    if (!t->cancelled && !t->aborted && !t->incomplete) {
        t->heat_rate = slope(idle, load);
        t->cool_rate = slope(load, cool);
    }
    report("Telemetry: samples=%u heating=%s mC/s cooling=%s mC/s AC changes=%u%s\n",
           t->count, number(a,t->heat_rate), number(b,t->cool_rate),
           t->transitions, t->ac_gap ? " (AC data incomplete)" : "");
    report("Throttle intervals: package=%s core=%s first observed=%s ms\n",
           t->package_seen ? number(b,t->package_intervals) : "N/A",
           t->core_seen ? number(c,t->core_intervals) : "N/A", number(a,t->first_throttle_ms));
    if (t->transitions) report("Power changed during testing. Excluded from calibration.\n");
    if (t->longest_run >= 3)
        report("Battery discharge on AC for %u consecutive load samples. Check power delivery and hybrid power policy.\n",
               t->longest_run);
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)
#define VALUE(v) do { if ((v) == NO_VALUE) { ADD("null"); } else { ADD("%" PRId64, (v)); } } while (0)

bool trace_json(const struct telemetry *t, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!t->count) return true;
    ADD("  \"telemetry\":{\"limit_mc\":%" PRId64 ",\"ac_changes\":%u,\"ac_gap\":%s,"
        "\"discharge_streak\":%u,\"power_warning\":%s,\"cancelled\":%s,\"aborted\":%s,"
        "\"incomplete\":%s,\"missing_cpu_temperature\":%s,\"package_intervals\":",
        t->limit_mc,t->transitions,t->ac_gap?"true":"false",t->longest_run,
        trace_warning(t)?"true":"false",t->cancelled?"true":"false",t->aborted?"true":"false",
        t->incomplete?"true":"false",t->missing_temp?"true":"false");
    VALUE(t->package_seen ? (int64_t)t->package_intervals : NO_VALUE);
    ADD(",\"core_intervals\":"); VALUE(t->core_seen ? (int64_t)t->core_intervals : NO_VALUE);
    ADD(",\"first_throttle_ms\":");
    VALUE(t->first_throttle_ms);
    ADD(",\"heating_mc_s\":"); VALUE(t->heat_rate);
    ADD(",\"cooling_mc_s\":"); VALUE(t->cool_rate);
    ADD(",\"columns\":[\"ms\",\"phase\",\"cpu_mc\",\"cpu0_mhz\",\"package_mw\",\"fan_max_rpm\","
        "\"ac\",\"battery_mw\",\"battery_mv\",\"adapter_mw\",\"package_event\",\"core_event\",\"units_s\"],\"samples\":[");
    for (unsigned i=0; i<t->count; ++i) {
        const struct telemetry_sample *s = &t->samples[i];
        ADD("%s[%" PRIu64 ",\"%s\"", i?",":"", s->ms, phase_name(s->phase));
        int64_t fields[] = {s->temp,s->mhz,s->package_mw,s->fan,s->ac,s->battery_mw,
                            s->battery_mv,s->adapter_mw,s->package_event,s->core_event,s->rate};
        for (size_t j=0; j<sizeof fields/sizeof fields[0]; j++) {
            ADD(","); VALUE(fields[j]);
        }
        ADD("]");
    }
    ADD("]},\n");
    return true;
}
