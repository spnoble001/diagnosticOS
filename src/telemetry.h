#pragma once
#include "status.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define TRACE_CAP 352u /* baseline + 10 idle + 10 ramp + 300 load + 30 cooling */
#define TRACE_JSON_SIZE (TRACE_CAP * 320u + 1024u)
#define NO_VALUE INT64_MIN
enum phase { IDLE, RAMP, LOAD, COOL };
struct telemetry_sample {
    uint64_t ms;
    enum phase phase;
    int64_t temp, mhz, package_mw, fan, ac, battery_mw, battery_mv, adapter_mw;
    int64_t package_event, core_event, rate;
};
struct telemetry {
    struct telemetry_sample samples[TRACE_CAP];
    unsigned count, transitions, discharge_run, longest_run;
    unsigned package_intervals, core_intervals;
    int64_t first_throttle_ms, heat_rate, cool_rate, limit_mc;
    int last_ac;
    bool package_seen, core_seen;
    bool ac_gap, cancelled, aborted, incomplete, missing_temp;
};
struct telemetry_sample empty_sample(enum phase phase, uint64_t ms);
void sample_power(struct telemetry_sample *s);
void trace_add(struct telemetry *t, struct telemetry_sample s);
void trace_finish(struct telemetry *t);
bool trace_warning(const struct telemetry *t);
const char *phase_name(enum phase phase);
bool trace_json(const struct telemetry *t, char *out, size_t cap);
int64_t cpu_limit_mc(void);
