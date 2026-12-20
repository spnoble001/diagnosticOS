#include "correlate.h"
#include "engine.h"
#include "export.h"
#include "output.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char *corr_confidence_name(enum corr_confidence c)
{
    switch (c) {
    case CONF_HIGH: return "HIGH";
    case CONF_MEDIUM: return "MEDIUM";
    default: return "LOW";
    }
}

static bool find_first_event_ms(const struct event_log *log, uint16_t type, uint64_t *out_ms)
{
    if (!log) return false;
    for (unsigned i = 0; i < log->count; ++i) {
        if (log->items[i].event_type == type) {
            if (out_ms) *out_ms = log->items[i].timestamp_ms;
            return true;
        }
    }
    return false;
}

static bool find_first_source_ms(const struct event_log *log, uint16_t src, uint64_t *out_ms)
{
    if (!log) return false;
    for (unsigned i = 0; i < log->count; ++i) {
        if (log->items[i].source == src && log->items[i].severity >= EVT_WARN) {
            if (out_ms) *out_ms = log->items[i].timestamp_ms;
            return true;
        }
    }
    return false;
}

static const struct pcie_device *find_pcie_by_addr(const struct pcie_report *bus,
                                                   const char *addr)
{
    if (!bus || !addr || !*addr) return NULL;
    for (unsigned i = 0; i < bus->count; ++i) {
        if (!strcmp(bus->rows[i].addr, addr))
            return &bus->rows[i];
    }
    return NULL;
}

static const struct pcie_device *match_drive_pcie(const struct pcie_report *bus,
                                                  const struct drive *d)
{
    if (!bus || !d) return NULL;
    if (*d->pci_addr) {
        const struct pcie_device *match = find_pcie_by_addr(bus, d->pci_addr);
        if (match) return match;
    }
    /* Fallback only when there is a single storage PCIe endpoint and an NVMe drive. */
    if (d->nvme) {
        const struct pcie_device *only = NULL;
        for (unsigned i = 0; i < bus->count; ++i) {
            if (!bus->rows[i].is_storage) continue;
            if (only) return NULL;
            only = &bus->rows[i];
        }
        return only;
    }
    return NULL;
}

static void add_finding(struct correlation_report *r, const char *code,
                        const char *domains, enum status sev,
                        enum corr_confidence conf, bool has_ts, uint64_t ts,
                        const char *summary, const char *action)
{
    if (!r) return;
    if (r->count >= CORR_LIMIT) {
        r->overflow = true;
        return;
    }
    struct corr_finding *f = &r->items[r->count++];
    *f = (struct corr_finding){
        .code = code,
        .domains = domains,
        .severity = sev,
        .confidence = conf,
        .first_ms = ts,
        .has_timestamp = has_ts
    };
    snprintf(f->summary, sizeof f->summary, "%s", summary ? summary : "");
    snprintf(f->action, sizeof f->action, "%s", action ? action : "");
    if (sev == FAIL) ++r->corroborated_faults;
    else if (sev == WARN) ++r->cross_domain_warnings;
}

__attribute__((format(printf, 9, 10)))
static void add_finding_fmt(struct correlation_report *r, const char *code,
                            const char *domains, enum status sev,
                            enum corr_confidence conf, bool has_ts, uint64_t ts,
                            const char *action, const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    add_finding(r, code, domains, sev, conf, has_ts, ts, buf, action);
}

void correlate_run(struct assessment *a)
{
    if (!a) return;
    struct correlation_report *r = &a->corr;
    *r = (struct correlation_report){.status = PASS};

    /* 1. Storage <-> PCIe / SATA communication correlation. */
    for (unsigned i = 0; i < a->drives.count; ++i) {
        const struct drive *d = &a->drives.rows[i];
        const struct pcie_device *p = match_drive_pcie(&a->bus, d);
        uint64_t ts = 0;

        if (!d->nvme && d->before.status == PASS &&
            d->reason && !strcmp(d->reason, "sata_crc_delta")) {
            bool has_ts = find_first_event_ms(&a->events, EVT_SATA_CRC_DELTA, &ts);
            add_finding_fmt(r, "SATA_LINK_CRC_HEALTHY_MEDIA", "storage,sata", WARN, CONF_HIGH,
                            has_ts, ts,
                            "Inspect or replace SATA cable, interposer and motherboard port before replacing drive",
                            "%s SMART media counters are clean, but UDMA CRC increased (%" PRId64 " -> %" PRId64 ")",
                            d->name, d->before.udma_crc, d->after.udma_crc);
        }

        if (p) {
            bool bus_bad = p->result == FAIL || p->result == WARN;
            bool has_ts = find_first_source_ms(&a->events, EVT_SRC_PCIE, &ts);
            if (d->before.status == PASS && d->result == PASS && bus_bad) {
                enum corr_confidence conf =
                    (p->cor_delta || p->nonfatal_delta || p->fatal_delta ||
                     p->up_cor_delta || p->up_nonfatal_delta || p->up_fatal_delta ||
                     p->width_changes) ? CONF_HIGH : CONF_MEDIUM;
                add_finding_fmt(r, "PCIE_BUS_INSTABILITY_HEALTHY_SSD", "storage,pcie",
                                p->result, conf, has_ts, ts,
                                "Inspect M.2 seating, slot connector and motherboard PCIe path before replacing SSD",
                                "%s SMART and reads passed, but PCIe %s reported %s",
                                d->name, p->addr, p->reason ? p->reason : "instability");
            } else if (d->result == FAIL && bus_bad) {
                add_finding_fmt(r, "STORAGE_READ_FAULT_WITH_PCIE_ERROR", "storage,pcie",
                                FAIL, CONF_HIGH, has_ts, ts,
                                "Test SSD in a known-good slot and inspect M.2 connector before condemning media",
                                "%s failure (%s) coincided with PCIe %s error (%s)",
                                d->name, d->reason ? d->reason : "fail",
                                p->addr, p->reason ? p->reason : "bus_error");
            } else if (d->result == FAIL && p->result == PASS && !p->aer_lost) {
                bool has_aer = p->aer_available || p->up_aer_available;
                bool has_read_ts = find_first_event_ms(&a->events, EVT_STORAGE_READ_ERROR, &ts);
                add_finding_fmt(r, "STORAGE_MEDIA_FAULT_CLEAN_BUS", "storage,pcie",
                                FAIL, has_aer ? CONF_HIGH : CONF_MEDIUM, has_read_ts, ts,
                                "Prioritize data recovery and replace drive; PCIe bus telemetry is clean",
                                "%s failed (%s) over stable PCIe link %s with no bus errors",
                                d->name, d->reason ? d->reason : "fail", p->addr);
            }
        }
    }

    /* 2. Power delivery <-> Thermal / Performance correlation. */
    bool throttled = a->trace.package_intervals > 0 || a->trace.core_intervals > 0;
    bool low_retention = a->bench_has_retention && a->bench_retention_pct < 85;
    bool perf_degraded = a->performance == WARN || a->performance == FAIL;
    if (trace_warning(&a->trace)) {
        uint64_t ts = 0;
        bool has_ts = find_first_event_ms(&a->events, EVT_POWER_AC_DISCHARGE, &ts) ||
                      find_first_event_ms(&a->events, EVT_POWER_AC_CHANGE, &ts);
        bool compounded = throttled || low_retention || perf_degraded;
        add_finding_fmt(r, "POWER_DELIVERY_UNDER_LOAD",
                        compounded ? "power,thermal,performance" : "power,thermal",
                        WARN, compounded ? CONF_HIGH : CONF_MEDIUM, has_ts, ts,
                        "Verify AC adapter wattage, USB-C PD negotiation and charging circuit",
                        "Supply instability under load (AC changes=%u, AC discharge streak=%u)%s",
                        a->trace.transitions, a->trace.longest_run,
                        compounded ? " coincided with load throttling or retention drop" : "");
    }

    /* 3. Thermal throttling <-> Performance / retention correlation. */
    if ((throttled || a->thermal_aborted) && (low_retention || perf_degraded || a->thermal_aborted) &&
        !trace_warning(&a->trace)) {
        uint64_t ts = 0;
        bool has_ts = a->trace.first_throttle_ms != NO_VALUE;
        if (has_ts) ts = (uint64_t)a->trace.first_throttle_ms;
        else has_ts = find_first_event_ms(&a->events, EVT_THERMAL_ABORT, &ts);
        add_finding_fmt(r, "THERMAL_THROTTLING_PERF_IMPACT", "thermal,performance",
                        a->thermal_aborted ? FAIL : WARN, CONF_HIGH, has_ts, ts,
                        "Inspect heatsink contact, thermal paste, cooling fan and airflow",
                        "Thermal limit/throttling (pkg=%u core=%u) impacted load%s",
                        a->trace.package_intervals, a->trace.core_intervals,
                        a->thermal_aborted ? " (aborted at safety ceiling)" : " (reduced retention)");
    }

    /* 4. Post-load thermal recovery deficit. */
    if (a->trace.count > 0 && a->has_temp_sensor && a->peak_temp_mc >= 85000 &&
        a->trace.cool_rate != NO_VALUE && a->trace.cool_rate > -500) {
        add_finding_fmt(r, "THERMAL_COOLING_DEFICIT", "thermal",
                        a->thermal_aborted ? FAIL : WARN, CONF_MEDIUM, false, 0,
                        "Inspect fan operation, heatsink mounting and exhaust blockage",
                        "Slow cooldown (%" PRId64 " mC/s) after hot peak (%" PRId64 " mC)",
                        a->trace.cool_rate, a->peak_temp_mc);
    }

    /* 5. Systemic memory failure impact across CPU / Storage. */
    if (a->memory == FAIL) {
        bool downstream = a->cpu == FAIL || a->drives.mode == PASSIVE;
        add_finding_fmt(r, "MEMORY_FAULT_SYSTEMIC_RISK",
                        downstream ? "memory,cpu,storage" : "memory",
                        FAIL, CONF_HIGH, false, 0,
                        "Isolate or replace faulty RAM first, then re-run full diagnostics",
                        "Confirmed memory error (%s)%s",
                        memory_result(a),
                        downstream ? "; downstream CPU or active storage tests cannot be trusted" : "");
    }

    /* 6. CPU fault or stop near thermal ceiling. */
    if ((a->cpu == FAIL && (a->integrity.hot || (a->integrity.has_peak && a->integrity.peak_mc >= 90000))) ||
        a->integrity.hot) {
        add_finding_fmt(r, "CPU_THERMAL_COUPLING", "cpu,thermal",
                        FAIL, CONF_MEDIUM, false, 0,
                        "Verify CPU cooling and re-test CPU integrity at safe temperature before replacing CPU/board",
                        "CPU %s occurred near thermal ceiling (peak=%" PRId64 " mC)",
                        a->cpu == FAIL ? "mismatch" : "stop",
                        a->integrity.has_peak ? a->integrity.peak_mc : a->peak_temp_mc);
    }

    /* 6b. PCIe link instability affecting non-storage peripherals (GPU/Wi-Fi/Ethernet). */
    for (unsigned i = 0; i < a->periph.pci_count; ++i) {
        const struct pci_periph *pp = &a->periph.pci[i];
        const struct pcie_device *pd = find_pcie_by_addr(&a->bus, pp->addr);
        if (!pd || (pd->result != WARN && pd->result != FAIL)) continue;
        bool bad_init = pp->result == WARN;
        add_finding_fmt(r, "PERIPH_PCIE_LINK_INSTABILITY", "pcie,periph",
                        pd->result == FAIL ? FAIL : WARN,
                        bad_init ? CONF_HIGH : CONF_MEDIUM, false, 0,
                        "Inspect M.2/PCIe slot seating and antenna/board traces for this peripheral",
                        "%s %s (%s) shows PCIe %s (AER cor+%" PRIu64 " uncor+%" PRIu64 " lost=%s)",
                        pp->vendor_name, pp->category, pp->addr, status_name(pd->result),
                        pd->cor_delta + pd->up_cor_delta,
                        pd->nonfatal_delta + pd->fatal_delta + pd->up_nonfatal_delta + pd->up_fatal_delta,
                        pd->lost ? "yes" : "no");
    }

    /* 7. Telemetry blind spots / incomplete observability. */
    if (a->bus.aer_lost_devices > 0) {
        uint64_t ts = 0;
        bool has_ts = find_first_event_ms(&a->events, EVT_PCIE_AER_LOST, &ts);
        add_finding_fmt(r, "PCIE_AER_TELEMETRY_LOST", "pcie", WARN, CONF_HIGH, has_ts, ts,
                        "Review PCIe controller stability; AER counter disappeared or reset mid-run",
                        "%u PCIe device(s) lost AER telemetry between baseline and final check",
                        a->bus.aer_lost_devices);
    }
    if (a->trace.missing_temp || !strcmp(a->boot.verdict, "SKIPPED") ||
        a->drives.overflow || a->bus.overflow || a->events.overflow) {
        add_finding_fmt(r, "TELEMETRY_COVERAGE_LIMIT", "coverage", PASS, CONF_HIGH, false, 0,
                        "Review missing sensors or run pre-OS memory test for full confidence",
                        "Coverage limits:%s%s%s",
                        a->trace.missing_temp ? " no-CPU-temp" : "",
                        !strcmp(a->boot.verdict, "SKIPPED") ? " preOS-RAM-skipped" : "",
                        (a->drives.overflow || a->bus.overflow || a->events.overflow) ? " table-overflow" : "");
    }

    if (r->corroborated_faults) r->status = FAIL;
    else if (r->cross_domain_warnings || r->overflow) r->status = WARN;
    else r->status = PASS;

    if (r->count) {
        report("--- Cross-component correlation ---\n");
        for (unsigned i = 0; i < r->count; ++i) {
            const struct corr_finding *f = &r->items[i];
            report("Correlate %s [%s | %s | conf=%s]: %s\n",
                   status_name(f->severity), f->code, f->domains,
                   corr_confidence_name(f->confidence), f->summary);
            report("  Action: %s\n", f->action);
        }
    }
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

bool correlate_json(const struct correlation_report *r, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!r || (!r->count && !r->overflow)) return true;
    ADD("  \"correlation\":{\"status\":\"%s\",\"corroborated_faults\":%u,"
        "\"cross_domain_warnings\":%u,\"overflow\":%s,\"findings\":[",
        status_name(r->status), r->corroborated_faults, r->cross_domain_warnings,
        r->overflow ? "true" : "false");
    for (unsigned i = 0; i < r->count; ++i) {
        const struct corr_finding *f = &r->items[i];
        char es[256], ea[256];
        json_escape(f->summary, es, sizeof es);
        json_escape(f->action, ea, sizeof ea);
        ADD("%s{\"code\":\"%s\",\"domains\":\"%s\",\"severity\":\"%s\",\"confidence\":\"%s\",",
            i ? "," : "", f->code, f->domains, status_name(f->severity),
            corr_confidence_name(f->confidence));
        if (f->has_timestamp) ADD("\"first_ms\":%" PRIu64 ",", f->first_ms);
        else ADD("\"first_ms\":null,");
        ADD("\"summary\":\"%s\",\"action\":\"%s\"}", es, ea);
    }
    ADD("]},\n");
    return true;
}
