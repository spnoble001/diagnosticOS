#include "ui.h"
#include "audit.h"
#include "output.h"
#include "profile.h"
#include <dirent.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

bool temp_mc_plausible(int64_t mc)
{
    return mc >= 1000 && mc <= 130000;
}

unsigned throughput_retention_pct(uint64_t initial_ops, uint64_t sustained_ops, bool *valid)
{
    if (!initial_ops) {
        if (valid) *valid = false;
        return 0;
    }
    if (valid) *valid = true;
    return (unsigned)((sustained_ops * 100u) / initial_ops);
}

bool rapl_avg_power_mw(uint64_t start_uj, uint64_t end_uj, uint64_t max_range_uj,
                       uint64_t elapsed_ms, uint64_t *mw_out)
{
    if (!mw_out || !elapsed_ms) return false;
    uint64_t delta_uj = 0;
    if (end_uj >= start_uj) {
        delta_uj = end_uj - start_uj;
    } else if (max_range_uj > start_uj) {
        delta_uj = (max_range_uj - start_uj) + end_uj;
    } else {
        return false;
    }
    /* (uJ / ms) = (1e-6 J / 1e-3 s) = 1e-3 W = mW. */
    *mw_out = delta_uj / elapsed_ms;
    return true;
}

static bool read_line_path(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)len, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok;
}

static bool read_i64_path(const char *path, int64_t *out)
{
    char buf[64];
    if (!read_line_path(path, buf, sizeof buf)) return false;
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (!end || end == buf || *end) return false;
    *out = (int64_t)v;
    return true;
}

static bool read_u64_path(const char *path, uint64_t *out)
{
    int64_t v = 0;
    if (!read_i64_path(path, &v) || v < 0) return false;
    *out = (uint64_t)v;
    return true;
}

static bool read_hwmon_max_temp(const char *dir, int64_t *best_mc)
{
    DIR *d = opendir(dir);
    if (!d) return false;
    bool found = false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "temp", 4)) continue;
        size_t nlen = strlen(e->d_name);
        if (nlen < 10 || strcmp(e->d_name + nlen - 6, "_input")) continue;
        char path[256];
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path)
            continue;
        int64_t mc = 0;
        if (read_i64_path(path, &mc) && temp_mc_plausible(mc)) {
            if (!found || mc > *best_mc) {
                *best_mc = mc;
                found = true;
            }
        }
    }
    closedir(d);
    return found;
}


int hwmon_cpu_priority(const char *name)
{
    static const char *const preferred[] = {"coretemp", "k10temp", "zenpower"};
    if (!name) return -1;
    for (int p = 0; p < (int)(sizeof preferred / sizeof preferred[0]); ++p) {
        if (!strcmp(name, preferred[p])) return p;
    }
    return -1;
}

static bool thermal_zone_is_cpu(const char *type)
{
    if (!type || !*type) return false;
    return !strcmp(type, "x86_pkg_temp") ||
           !strcmp(type, "TCPU") || !strncmp(type, "cpu", 3) ||
           !strncmp(type, "CPU", 3);
}

bool read_cpu_temp_mc(int64_t *out_mc)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (d) {
        int best_prio = 99;
        int64_t best_mc = 0;
        bool found = false;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.') continue;
            char dir[192], name_path[224], name[64];
            if (snprintf(dir, sizeof dir, "/sys/class/hwmon/%s", e->d_name) >= (int)sizeof dir)
                continue;
            if (snprintf(name_path, sizeof name_path, "%s/name", dir) >= (int)sizeof name_path)
                continue;
            if (!read_line_path(name_path, name, sizeof name)) continue;
            int prio = hwmon_cpu_priority(name);
            if (prio < 0 || prio > best_prio) continue;
            int64_t mc = 0;
            if (read_hwmon_max_temp(dir, &mc)) {
                if (!found || prio < best_prio || mc > best_mc) {
                    best_prio = prio;
                    best_mc = mc;
                    found = true;
                }
            }
        }
        closedir(d);
        if (found) {
            *out_mc = best_mc;
            return true;
        }
    }

    d = opendir("/sys/class/thermal");
    if (!d) return false;
    bool found = false;
    int64_t best_mc = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "thermal_zone", 12)) continue;
        char type_path[224], temp_path[224], ztype[64];
        if (snprintf(type_path, sizeof type_path, "/sys/class/thermal/%s/type", e->d_name) >= (int)sizeof type_path ||
            snprintf(temp_path, sizeof temp_path, "/sys/class/thermal/%s/temp", e->d_name) >= (int)sizeof temp_path)
            continue;
        if (!read_line_path(type_path, ztype, sizeof ztype) || !thermal_zone_is_cpu(ztype))
            continue;
        int64_t mc = 0;
        if (read_i64_path(temp_path, &mc) && temp_mc_plausible(mc)) {
            if (!found || mc > best_mc) {
                best_mc = mc;
                found = true;
            }
        }
    }
    closedir(d);
    if (found) *out_mc = best_mc;
    return found;
}

static bool read_cpu_freq_mhz(unsigned *out_mhz)
{
    uint64_t khz = 0;
    if (read_u64_path("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", &khz) ||
        read_u64_path("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_cur_freq", &khz)) {
        if (khz > 0) {
            *out_mhz = (unsigned)(khz / 1000u);
            return true;
        }
    }
    return false;
}

static bool read_rapl_energy(uint64_t *energy_uj, uint64_t *max_range_uj)
{
    if (!read_u64_path("/sys/class/powercap/intel-rapl:0/energy_uj", energy_uj))
        return false;
    *max_range_uj = 0;
    read_u64_path("/sys/class/powercap/intel-rapl:0/max_energy_range_uj", max_range_uj);
    return true;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

struct worker_ctx {
    unsigned id;
    _Atomic int *stop;
    _Atomic uint64_t ops;
};

static uint64_t rotl64(uint64_t x, unsigned n)
{
    return (x << n) | (x >> (64 - n));
}

static void *load_worker(void *arg)
{
    struct worker_ctx *w = arg;
    uint64_t s = ((uint64_t)w->id + 1u) * UINT64_C(0x9e3779b97f4a7c15);
    double f1 = 1.000123 + (double)w->id * 0.001;
    double f2 = 0.999877 - (double)w->id * 0.0005;
    while (!atomic_load_explicit(w->stop, memory_order_relaxed)) {
        for (int i = 0; i < 4096; ++i) {
            s = rotl64(s + (uint64_t)i, 17) ^ UINT64_C(0xd6e8feb86659fd93);
            s *= UINT64_C(0xa0761d6478bd642f);
            f1 = f1 * 1.0000001 + f2 * 0.0000003;
            f2 = f2 * 0.9999999 + 0.0000002;
        }
        if (f1 > 1e6 || f1 < -1e6) f1 = 1.000123;
        if (f2 > 1e6 || f2 < -1e6) f2 = 0.999877;
        atomic_fetch_add_explicit(&w->ops, 1, memory_order_relaxed);
    }
    /* Prevent dead-code elimination of the inner loop. */
    volatile uint64_t sink = s ^ (uint64_t)f1;
    (void)sink;
    return NULL;
}

static void read_cpu_model(char *buf, size_t len)
{
    buf[0] = 0;
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "model name", 10)) continue;
        char *v = strchr(line, ':');
        if (!v) continue;
        v++;
        v += strspn(v, " \t");
        v[strcspn(v, "\r\n")] = 0;
        snprintf(buf, len, "%s", v);
        break;
    }
    fclose(f);
}

/* Restrict lower trip limits to CPU hwmon chips. Never raise the hard ceiling. */
int64_t cpu_limit_mc(void)
{
    static int64_t limit;
    if (limit) return limit;
    limit = THERMAL_ABORT_MC;
    DIR *dir = opendir("/sys/class/hwmon");
    if (!dir) return limit;
    struct dirent *e;
    while ((e = readdir(dir))) {
        char path[256], name[64];
        if (strncmp(e->d_name,"hwmon",5)) continue;
        snprintf(path,sizeof path,"/sys/class/hwmon/%.64s/name",e->d_name);
        if (!read_line_path(path,name,sizeof name) || hwmon_cpu_priority(name) < 0) continue;
        for (unsigned i=1; i<=128; i++) {
            int64_t mc;
            char in_path[256];
            snprintf(in_path,sizeof in_path,"/sys/class/hwmon/%.64s/temp%u_input",e->d_name,i);
            if (access(in_path, F_OK) != 0) continue;
            snprintf(path,sizeof path,"/sys/class/hwmon/%.64s/temp%u_crit",e->d_name,i);
            if (read_i64_path(path,&mc) && mc >= 50000 && mc < limit) limit = mc;
        }
    }
    closedir(dir);
    return limit;
}

static int64_t fan_max(void)
{
    DIR *dir = opendir("/sys/class/hwmon");
    if (!dir) return NO_VALUE;
    struct dirent *e;
    int64_t best = NO_VALUE;
    while ((e = readdir(dir))) {
        if (e->d_name[0] == '.') continue;
        char path[256];
        snprintf(path,sizeof path,"/sys/class/hwmon/%.64s",e->d_name);
        DIR *chip = opendir(path);
        if (!chip) continue;
        struct dirent *attr;
        while ((attr = readdir(chip))) {
            unsigned id;
            int end = 0;
            if (sscanf(attr->d_name,"fan%u_input%n",&id,&end)!=1 || !end || attr->d_name[end]) continue;
            snprintf(path,sizeof path,"/sys/class/hwmon/%.64s/fan%u_input",e->d_name,id);
            int64_t rpm;
            if (read_i64_path(path,&rpm) && rpm >= 0 && rpm <= 100000 && rpm > best) best = rpm;
        }
        closedir(chip);
    }
    closedir(dir);
    return best;
}

struct counters {
    uint64_t last[2][256], energy, range, ms;
    bool energy_ok;
};

/* One signal per scope and interval. Sibling CPUs may expose the same counter. */
static void read_events(struct counters *c, struct telemetry_sample *s)
{
    DIR *dir = opendir("/sys/devices/system/cpu");
    if (!dir) return;
    struct dirent *e;
    while ((e = readdir(dir))) {
        unsigned id;
        char extra;
        if (sscanf(e->d_name,"cpu%u%c",&id,&extra)!=1 || id>=256) continue;
        for (unsigned j=0; j<2; j++) {
            char path[192];
            snprintf(path,sizeof path,"/sys/devices/system/cpu/cpu%u/thermal_throttle/%s_throttle_count",
                     id,j?"core":"package");
            uint64_t v, old = c->last[j][id];
            int64_t *event = j ? &s->core_event : &s->package_event;
            if (!read_u64_path(path,&v)) { c->last[j][id]=UINT64_MAX; continue; }
            if (old != UINT64_MAX && v >= old && *event != 1) *event = v > old;
            c->last[j][id] = v;
        }
    }
    closedir(dir);
}

#ifdef TRACE_TEST
extern void fixture_sample(struct telemetry_sample *s);
#endif

static void capture(struct telemetry *t, struct counters *c, struct telemetry_sample *s)
{
    unsigned mhz;
    if (read_cpu_freq_mhz(&mhz)) s->mhz = mhz;
    s->fan = fan_max();
    sample_power(s);
    read_events(c,s);
    uint64_t energy, range, mw;
    bool ok = read_rapl_energy(&energy,&range);
    if (ok && c->energy_ok && range == c->range &&
        rapl_avg_power_mw(c->energy,energy,range,s->ms-c->ms,&mw) && mw <= 2000000)
        s->package_mw = mw;
    c->energy_ok = ok;
    if (ok) { c->energy = energy; c->range = range; c->ms = s->ms; }
#ifdef TRACE_TEST
    fixture_sample(s);
#endif
    trace_add(t,*s);
}

static uint64_t operations(struct worker_ctx *ctx, unsigned n)
{
    uint64_t sum = 0;
    for (unsigned i=0; i<n; ++i)
        sum += atomic_load_explicit(&ctx[i].ops,memory_order_relaxed);
    return sum;
}

static void observe_temp(struct assessment *a, int64_t mc)
{
    if (mc == NO_VALUE) return;
    if (!a->has_temp_sensor || mc > a->peak_temp_mc) a->peak_temp_mc = mc;
    a->has_temp_sensor = true;
    if (mc >= a->trace.limit_mc) a->trace.aborted = true;
}

enum status thermal_run(unsigned requested_s, unsigned cooldown_secs,
                        const char *profile_path, struct assessment *a)
{
    if (!a || requested_s < 6 || requested_s > 300 || cooldown_secs > 30) return UNAVAILABLE;
    struct telemetry *t = &a->trace;
    *t = (struct telemetry){.limit_mc=cpu_limit_mc()};
    a->bench_duration_s = requested_s;
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned workers = ncpu > 64 ? 64u : ncpu > 0 ? (unsigned)ncpu : 1u;
    unsigned ramp = requested_s >= 30 ? 10 : 2;
    unsigned duration[] = {requested_s >= 30 ? 10 : 3, ramp, requested_s, cooldown_secs};
    pthread_t threads[64];
    struct worker_ctx ctx[64];
    struct counters counters = {0};
    memset(counters.last,0xff,sizeof counters.last);
    _Atomic int stop = 0;
    unsigned started = 0, measured = 0, window = requested_s / 3;
    uint64_t initial = 0, sustained = 0, load_start = 0, window_start = 0, window_ops = 0;
    report("--- Multicore load and thermal response (%s) ---\n", BENCHMARK_VERSION);
    report("CPU safety limit: %" PRId64 " mC | idle=%u ramp=%u load=%u cooldown=%u s\n",
           t->limit_mc,duration[IDLE],ramp,requested_s,cooldown_secs);
    ui_flush_input();
    struct telemetry_sample base = empty_sample(IDLE,session_ms());
    read_cpu_temp_mc(&base.temp);
    capture(t,&counters,&base);
    observe_temp(a,base.temp);
    if (t->aborted)
        event_log_add(&a->events, EVT_SRC_THERMAL, EVT_THERMAL_ABORT, 0, EVT_FAIL,
                      (uint64_t)t->limit_mc, (uint64_t)a->peak_temp_mc);
    bool warm = base.temp >= 60000;
    bool sensor_seen = base.temp != NO_VALUE;
    for (enum phase phase=IDLE; phase<=COOL && !t->cancelled && !t->aborted && !t->incomplete; phase++) {
        char title[72];
        snprintf(title,sizeof title,"Power and thermal  /  %s  /  Q or Esc to stop",phase_name(phase));
        ui_progress(title);
        report("Phase %s | %u s\n",phase_name(phase),duration[phase]);
        uint64_t last_ms = now_ms(), last_ops = operations(ctx,started);
        if (phase == LOAD) {
            load_start = window_start = last_ms;
            window_ops = last_ops;
        }
        for (unsigned i=1; i<=duration[phase]; ++i) {
            if (phase == RAMP) {
                unsigned target = (workers*i + ramp-1)/ramp;
                while (started < target) {
                    struct worker_ctx *w = &ctx[started];
                    w->id = started;
                    w->stop = &stop;
                    atomic_init(&w->ops,0);
                    if (pthread_create(&threads[started],NULL,load_worker,w)) {
                        report("Load incomplete: only %u/%u workers started\n",started,workers);
                        t->incomplete = true;
                        break;
                    }
                    ++started;
                }
                if (t->incomplete) break;
            }
            struct telemetry_sample s = empty_sample(phase,0);
            for (unsigned sub=1; sub<=10; sub++) {
                if (ui_test_cancel()) { t->cancelled = true; break; }
                usleep(100000);
                if (sub % 2) continue;
                int64_t mc;
                if (read_cpu_temp_mc(&mc)) {
                    observe_temp(a,mc);
                    s.temp=mc;
                    if (t->aborted) { atomic_store(&stop,1); break; }
                }
            }
            if (t->cancelled) {
                if (phase == LOAD) a->elapsed_ms = now_ms()-load_start;
                break;
            }
            uint64_t now = now_ms(), ops = operations(ctx,started);
            s.ms = session_ms();
            if (started && now>last_ms) s.rate = (ops-last_ops)*1000/(now-last_ms);
            last_ms = now;
            last_ops = ops;
            if (phase==LOAD) {
                a->elapsed_ms = now-load_start;
                if (i==window || i==requested_s) {
                    uint64_t rate = now>window_start ? (ops-window_ops)*1000/(now-window_start) : 0;
                    if (i==window) initial = rate;
                    else sustained = rate;
                }
                if (i==requested_s-window) { window_start=now; window_ops=ops; }
                ++measured;
                if (i==requested_s) atomic_store(&stop,1);
            }
            unsigned prev_tr = t->transitions, prev_pkg = t->package_intervals, prev_core = t->core_intervals;
            int prev_ac = t->last_ac;
            capture(t,&counters,&s);
            observe_temp(a,s.temp);
            if (t->transitions > prev_tr)
                event_log_add(&a->events, EVT_SRC_POWER, EVT_POWER_AC_CHANGE, 0, EVT_WARN,
                              prev_ac >= 0 ? (uint64_t)prev_ac : 0, s.ac >= 0 ? (uint64_t)s.ac : 0);
            if (t->discharge_run == 3)
                event_log_add(&a->events, EVT_SRC_POWER, EVT_POWER_AC_DISCHARGE, 0, EVT_WARN,
                              0, s.battery_mw < 0 ? (uint64_t)(-s.battery_mw) : 0);
            if (t->package_intervals > prev_pkg || t->core_intervals > prev_core)
                event_log_add(&a->events, EVT_SRC_THERMAL, EVT_THERMAL_THROTTLE, 0, EVT_WARN,
                              prev_pkg + prev_core, t->package_intervals + t->core_intervals);
            if (t->aborted) {
                event_log_add(&a->events, EVT_SRC_THERMAL, EVT_THERMAL_ABORT, 0, EVT_FAIL,
                              (uint64_t)t->limit_mc, (uint64_t)a->peak_temp_mc);
                break;
            }
            if (sensor_seen && s.temp == NO_VALUE) {
                t->incomplete = true;
                report("CPU temperature sensor lost. Stopping test.\n");
                break;
            }
            if (s.temp != NO_VALUE) {
                sensor_seen = true;
                if (phase == IDLE) warm = s.temp >= 60000;
            }
            ui_telemetry_tick(i,duration[phase],&s);
        }
        if (phase==LOAD || t->aborted || t->cancelled || t->incomplete) {
            atomic_store(&stop,1);
            for (unsigned j=0;j<started;j++) pthread_join(threads[j],NULL);
            a->bench_workers = started ? started : a->bench_workers;
            started = 0;
        }
    }
    a->thermal_aborted = t->aborted;
    bool complete = !t->aborted && !t->cancelled && !t->incomplete &&
                    measured==requested_s && initial && sustained;
    a->bench_complete = complete;
    a->bench_sustained_rate = complete ? sustained : 0;
    a->bench_has_retention = false;
    if (complete)
        a->bench_retention_pct = throughput_retention_pct(initial,sustained,&a->bench_has_retention);
    a->bench_ac_state = t->ac_gap || t->transitions ? -1 : t->last_ac;
    a->thermal = t->aborted ? FAIL : !complete || t->missing_temp ? UNAVAILABLE :
                 warm || t->package_intervals || t->core_intervals ? WARN : PASS;
    if (t->aborted) report("Thermal ABORT: CPU safety limit reached\n");
    if (t->cancelled) report("Thermal load: CANCELLED by operator\n");
    if (warm && !t->aborted)
        report("Thermal note: idle baseline remained warm (>=60.0 C); retention may be affected\n");
    report("Multicore load: workers=%u requested=%us elapsed=%" PRIu64 "ms | initial=%" PRIu64
           " units/s sustained=%" PRIu64 " units/s\n",a->bench_workers,requested_s,a->elapsed_ms,
           initial,a->bench_sustained_rate);
    if (complete) report("Throughput retention: %u%%\n",a->bench_retention_pct);
    if (a->has_temp_sensor) report("Thermal peak: %" PRId64 " mC\n",a->peak_temp_mc);
    else report("Thermal peak: N/A\n");
    trace_finish(t);
    char cpu_model[128] = "", vendor[128] = "", board[128] = "";
    read_cpu_model(cpu_model, sizeof cpu_model);
    read_line_path("/sys/class/dmi/id/sys_vendor", vendor, sizeof vendor);
    read_line_path("/sys/class/dmi/id/board_name", board, sizeof board);
    struct bench_context bench = {
        .bench_version = BENCHMARK_VERSION, .cpu_model = cpu_model,
        .vendor = vendor, .board = board, .ac_state = a->bench_ac_state,
        .workers = a->bench_workers, .duration_s = requested_s,
        .sustained_rate = a->bench_sustained_rate, .retention_pct = a->bench_retention_pct,
        .has_retention = a->bench_has_retention
    };
    if (complete && !t->missing_temp && a->bench_ac_state >= 0 && !trace_warning(t))
        a->performance = profile_compare_and_report(profile_path,&bench);
    else {
        report("Baseline comparison: N/A (%s)\n",
               !complete ? "incomplete run" : t->missing_temp ? "missing CPU temperature" :
               "unstable or unknown power supply");
        a->performance = UNAVAILABLE;
    }
    return a->performance;
}
