#include "decision.h"
#include "audit.h"
#include "engine.h"
#include "export.h"
#include "output.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

const char *decision_confidence_name(enum decision_confidence c)
{
    switch (c) {
    case DEC_CONF_HIGH: return "HIGH";
    case DEC_CONF_MEDIUM: return "MEDIUM";
    default: return "LOW";
    }
}

__attribute__((format(printf, 5, 6)))
static void add_reason(struct decision_report *d, const char *code,
                       const char *domain, enum status sev,
                       const char *fmt, ...)
{
    if (!d) return;
    if (d->reason_count >= DEC_MAX_REASONS) {
        d->reasons_overflow = true;
        return;
    }
    struct decision_reason *r = &d->reasons[d->reason_count++];
    *r = (struct decision_reason){
        .code = code,
        .domain = domain,
        .severity = sev
    };
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->detail, sizeof r->detail, fmt, ap);
    va_end(ap);
}

static void add_action(struct decision_report *d, const char *text)
{
    if (!d || !text || !*text) return;
    for (unsigned i = 0; i < d->action_count; ++i) {
        if (!strcmp(d->actions[i], text)) return;
    }
    if (d->action_count >= DEC_MAX_ACTIONS) {
        d->actions_overflow = true;
        return;
    }
    snprintf(d->actions[d->action_count++], sizeof d->actions[0], "%s", text);
}

static bool has_corr_code(const struct correlation_report *c, const char *code)
{
    if (!c || !code) return false;
    for (unsigned i = 0; i < c->count; ++i) {
        if (c->items[i].code && !strcmp(c->items[i].code, code))
            return true;
    }
    return false;
}

void decision_run(struct assessment *a)
{
    if (!a) return;
    struct decision_report *d = &a->decision;
    *d = (struct decision_report){
        .evaluated = true,
        .disposition = classify_disposition(a),
        .core_total = 4,
        .optional_total = 4
    };

    /* Coverage & observability breakdown. */
    if (a->cpu == PASS) ++d->core_passed;
    if (a->memory == PASS) ++d->core_passed;
    if (a->storage == PASS) ++d->core_passed;
    if (a->thermal == PASS) ++d->core_passed;

    if (a->battery == PASS) ++d->optional_passed;
    if (a->performance == PASS) ++d->optional_passed;
    if (a->pcie == PASS) ++d->optional_passed;
    if (a->corporate == PASS) ++d->optional_passed;

    d->preos_memory_verified = a->boot.verified && !strcmp(a->boot.verdict, "PASS");
    d->cpu_temp_available = a->has_temp_sensor && !a->trace.missing_temp;
    d->pcie_aer_available = a->bus.aer_supported_any;

    /* 1. FAIL blockers (ordered highest impact first). */
    if (a->memory == FAIL)
        add_reason(d, "MEMORY_FAIL", "memory", FAIL,
                   "Confirmed memory error (%s)", memory_result(a));
    if (a->cpu == FAIL)
        add_reason(d, "CPU_FAIL", "cpu", FAIL,
                   "CPU integrity verification failed (%u/%u logical CPUs passed)",
                   a->integrity.completed, a->integrity.eligible);
    if (a->storage == FAIL)
        add_reason(d, "STORAGE_FAIL", "storage", FAIL,
                   "Drive SMART protection failure or confirmed read error");
    if (a->pcie == FAIL)
        add_reason(d, "PCIE_BUS_FAIL", "pcie", FAIL,
                   "Uncorrectable PCIe AER error or unexpected device loss");
    if (a->thermal == FAIL)
        add_reason(d, "THERMAL_ABORT", "thermal", FAIL,
                   "CPU reached safety temperature ceiling (peak %" PRId64 " mC)",
                   a->has_temp_sensor ? a->peak_temp_mc : a->integrity.peak_mc);
    if (a->battery == FAIL)
        add_reason(d, "BATTERY_FAIL", "battery", FAIL,
                   "Battery full-charge health below service threshold (<60%%)");
    if (a->performance == FAIL)
        add_reason(d, "PERFORMANCE_FAIL", "performance", FAIL,
                   "Sustained performance below calibrated failure floor");
    if (a->corporate == FAIL)
        add_reason(d, "CORPORATE_FAIL", "corporate", FAIL,
                   "Corporate ownership/provisioning check failed");
    if (a->interactive.display == FAIL)
        add_reason(d, "INTERACTIVE_DISPLAY_FAIL", "interactive", FAIL,
                   "Operator confirmed display panel/backlight defect");
    if (a->interactive.keyboard == FAIL)
        add_reason(d, "INTERACTIVE_KEYBOARD_FAIL", "interactive", FAIL,
                   "Operator confirmed keyboard fault (tested=%u stuck=%u)",
                   a->interactive.kbd_keys_tested, a->interactive.kbd_stuck_keys);
    if (a->interactive.pointer == FAIL)
        add_reason(d, "INTERACTIVE_POINTER_FAIL", "interactive", FAIL,
                   "Operator confirmed touchpad/mouse fault");
    if (a->interactive.ports == FAIL)
        add_reason(d, "INTERACTIVE_PORTS_FAIL", "interactive", FAIL,
                   "Operator confirmed USB/Type-C port fault");
    if (a->interactive.camera == FAIL)
        add_reason(d, "INTERACTIVE_CAMERA_FAIL", "interactive", FAIL,
                   "Operator confirmed webcam fault");

    /* 2. WARN / telemetry-loss / power-stability blockers. */
    if (a->cpu == WARN)
        add_reason(d, "CPU_WARN", "cpu", WARN,
                   "CPU integrity reported a warning condition");
    if (a->memory == WARN)
        add_reason(d, "MEMORY_WARN", "memory", WARN,
                   "Memory check reported a warning (%s)", memory_result(a));
    if (a->pcie == WARN)
        add_reason(d, "PCIE_BUS_WARN", "pcie", WARN,
                   "PCIe width/speed degradation or new correctable AER errors");
    if (a->bus.aer_lost_devices > 0)
        add_reason(d, "PCIE_AER_LOST", "pcie", UNAVAILABLE,
                   "%u PCIe device(s) lost AER telemetry mid-session",
                   a->bus.aer_lost_devices);
    if (a->bus.overflow)
        add_reason(d, "PCIE_OVERFLOW", "pcie", UNAVAILABLE,
                   "PCIe device table limit reached (%u)", (unsigned)PCIE_LIMIT);
    if (trace_warning(&a->trace))
        add_reason(d, "POWER_SUPPLY_INSTABILITY", "power", WARN,
                   "AC transitions=%u, consecutive AC discharge samples=%u",
                   a->trace.transitions, a->trace.longest_run);
    if (a->storage == WARN)
        add_reason(d, "STORAGE_WARN", "storage", WARN,
                   "Drive wear/reallocation warning, thermal gate or SATA CRC delta");
    if (a->thermal == WARN)
        add_reason(d, "THERMAL_WARN", "thermal", WARN,
                   "Thermal throttling (pkg=%u core=%u) or warm idle baseline",
                   a->trace.package_intervals, a->trace.core_intervals);
    if (a->battery == WARN)
        add_reason(d, "BATTERY_WARN", "battery", WARN,
                   "Battery health in warning band (60%%-79%%)");
    if (a->performance == WARN)
        add_reason(d, "PERFORMANCE_WARN", "performance", WARN,
                   "Throughput or retention below calibrated P10 baseline");
    if (a->corporate == WARN)
        add_reason(d, "CORPORATE_REVIEW", "corporate", WARN,
                   "Asset tag or ACPI WPBT requires ownership verification");
    if (a->periph.init_failed_count > 0)
        add_reason(d, "PERIPH_WIFI_INIT_FAIL", "periph", WARN,
                   "%u Wi-Fi adapter(s) failed initialization despite staged firmware",
                   a->periph.init_failed_count);
    if (a->periph.rfkill_hard_count > 0)
        add_reason(d, "PERIPH_RFKILL_HARD", "periph", WARN,
                   "%u Wi-Fi adapter(s) hard-blocked by hardware RF switch",
                   a->periph.rfkill_hard_count);
    if (a->periph.status == WARN && !a->periph.init_failed_count && !a->periph.rfkill_hard_count)
        add_reason(d, "PERIPH_WARN", "periph", WARN,
                   "Peripheral or network adapter reported a warning condition");

    /* 3. UNAVAILABLE core gate blockers. */
    if (a->cpu == UNAVAILABLE)
        add_reason(d, "CPU_INCOMPLETE", "cpu", UNAVAILABLE,
                   "CPU integrity check incomplete or unavailable");
    if (a->memory == UNAVAILABLE)
        add_reason(d, "MEMORY_INCOMPLETE", "memory", UNAVAILABLE,
                   "Memory coverage incomplete (%s)", memory_result(a));
    if (a->storage == UNAVAILABLE)
        add_reason(d, "STORAGE_INCOMPLETE", "storage", UNAVAILABLE,
                   "Storage SMART or active read sampling incomplete");
    if (a->thermal == UNAVAILABLE)
        add_reason(d, "THERMAL_INCOMPLETE", "thermal", UNAVAILABLE, "%s",
                   a->trace.missing_temp ? "CPU temperature sensor unavailable"
                                         : "Thermal load sequence incomplete");

    /* 4. Prioritized, deduplicated technician actions:
     *    Correlated cross-domain recommendations come first so root-cause guidance
     *    (e.g. reseat M.2 before replacing SSD) beats generic single-component advice. */
    for (unsigned i = 0; i < a->corr.count; ++i) {
        if (a->corr.items[i].severity == FAIL)
            add_action(d, a->corr.items[i].action);
    }
    for (unsigned i = 0; i < a->corr.count; ++i) {
        if (a->corr.items[i].severity == WARN)
            add_action(d, a->corr.items[i].action);
    }

    if (a->memory == FAIL)
        add_action(d, "Isolate or replace faulty RAM modules and re-run UEFI Deep Memory Test");
    if (a->cpu == FAIL && !has_corr_code(&a->corr, "CPU_THERMAL_COUPLING"))
        add_action(d, "Re-test CPU integrity after verifying cooling and power delivery");
    if (a->storage == FAIL &&
        !has_corr_code(&a->corr, "STORAGE_READ_FAULT_WITH_PCIE_ERROR") &&
        !has_corr_code(&a->corr, "STORAGE_MEDIA_FAULT_CLEAN_BUS"))
        add_action(d, "Prioritize data recovery and replace failing storage drive");
    if (a->pcie == FAIL && !has_corr_code(&a->corr, "PCIE_BUS_INSTABILITY_HEALTHY_SSD"))
        add_action(d, "Inspect PCIe/M.2 connector, seating and system board traces");
    if (a->thermal == FAIL)
        add_action(d, "Service CPU cooling assembly (heatsink, thermal paste and fan) immediately");
    if (a->battery == FAIL)
        add_action(d, "Replace degraded battery pack before redeployment");
    if (a->interactive.display == FAIL)
        add_action(d, "Inspect eDP cable and replace defective LCD panel");
    if (a->interactive.keyboard == FAIL)
        add_action(d, "Replace faulty keyboard assembly or inspect ribbon flex cable");
    if (a->interactive.pointer == FAIL)
        add_action(d, "Inspect touchpad cable/seating and replace defective pointer module");
    if (a->interactive.ports == FAIL)
        add_action(d, "Inspect damaged USB/Type-C port connectors and daughterboard/motherboard");
    if (a->interactive.camera == FAIL)
        add_action(d, "Check webcam privacy shutter, lid flex cable and replace camera module");
    if (a->battery == WARN)
        add_action(d, "Inform operator of reduced battery capacity (60-79%)");
    if (a->corporate == WARN)
        add_action(d, "Verify corporate asset tag and MDM/Computrace de-enrollment before reuse");
    if (a->memory == UNAVAILABLE)
        add_action(d, "Complete pre-OS UEFI Deep Memory Test and verify USB report handoff");
    if (a->thermal == UNAVAILABLE && a->trace.missing_temp)
        add_action(d, "Verify BIOS/kernel CPU temperature sensor exposure; hardware protection unverified");
    if (a->periph.init_failed_count > 0)
        add_action(d, "Inspect M.2 Wi-Fi card seating, firmware pack compatibility and RF antennas");
    if (a->periph.rfkill_hard_count > 0)
        add_action(d, "Disable hardware wireless kill switch / BIOS WLAN lock and re-test Wi-Fi");
    if (a->periph.fw_missing_count > 0)
        add_action(d, "Stage external firmware pack via tools/stage_firmware.sh to enable active Wi-Fi test");
    if (!strcmp(a->boot.verdict, "SKIPPED") && a->memory == PASS)
        add_action(d, "Run pre-OS UEFI Deep Memory Test for full physical RAM coverage");

    /* 5. Calibration eligibility (matches collect_reports.py criteria for diag-mc-v2). */
    int64_t limit = a->trace.limit_mc > 0 ? a->trace.limit_mc : THERMAL_ABORT_MC;
    d->calibration_eligible =
        !strcmp(d->disposition, "REUSE_READY") &&
        d->core_passed == d->core_total &&
        a->bench_complete && !a->thermal_aborted &&
        a->has_temp_sensor && a->peak_temp_mc > 0 && a->peak_temp_mc < limit &&
        a->bench_ac_state >= 0 && a->bench_sustained_rate > 0 && a->bench_has_retention &&
        !trace_warning(&a->trace) && !a->trace.ac_gap && !a->trace.cancelled &&
        !a->trace.aborted && !a->trace.incomplete && !a->trace.missing_temp &&
        !a->bus.aer_lost_devices && !a->bus.overflow;

    /* 6. Conservative decision confidence calculation. */
    if (!strcmp(d->disposition, "NEEDS_SERVICE")) {
        d->confidence = DEC_CONF_HIGH;
    } else if (!strcmp(d->disposition, "REUSE_READY")) {
        unsigned gaps = 0;
        if (!d->preos_memory_verified) ++gaps;
        if (a->bus.count > 0 && !d->pcie_aer_available) ++gaps;
        if (a->battery == UNAVAILABLE) ++gaps;
        if (a->pcie == UNAVAILABLE) ++gaps;
        if (a->performance == UNAVAILABLE) ++gaps;
        if (gaps == 0) d->confidence = DEC_CONF_HIGH;
        else if (gaps <= 2) d->confidence = DEC_CONF_MEDIUM;
        else d->confidence = DEC_CONF_LOW;
    } else {
        /* MANUAL_REVIEW: high confidence if triggered by active WARN/bus loss,
         * medium if triggered by missing core sensors, low if minimal coverage ran. */
        bool active_warn =
            a->cpu == WARN || a->memory == WARN || a->storage == WARN ||
            a->battery == WARN || a->thermal == WARN || a->performance == WARN ||
            a->pcie == WARN || a->corporate == WARN || a->periph.status == WARN ||
            trace_warning(&a->trace) || a->bus.aer_lost_devices > 0;
        struct summary cov = coverage(a);
        unsigned ran = cov.passes + cov.warnings + cov.failures;
        if (active_warn) d->confidence = DEC_CONF_HIGH;
        else if (ran >= 3) d->confidence = DEC_CONF_MEDIUM;
        else d->confidence = DEC_CONF_LOW;
    }

    report("--- Diagnostic decision ---\n");
    report("Decision: %s | Confidence: %s | Core: %u/%u | Optional: %u/%u | Calibration: %s\n",
           d->disposition, decision_confidence_name(d->confidence),
           d->core_passed, d->core_total, d->optional_passed, d->optional_total,
           d->calibration_eligible ? "eligible" : "excluded");
    for (unsigned i = 0; i < d->reason_count; ++i) {
        report("  Reason [%s | %s | %s]: %s\n",
               status_name(d->reasons[i].severity), d->reasons[i].domain,
               d->reasons[i].code, d->reasons[i].detail);
    }
    for (unsigned i = 0; i < d->action_count; ++i) {
        report("  Next action %u: %s\n", i + 1u, d->actions[i]);
    }
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

bool decision_json(const struct decision_report *d, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!d || !d->evaluated) return true;
    ADD("  \"decision\":{\"disposition\":\"%s\",\"confidence\":\"%s\","
        "\"calibration_eligible\":%s,"
        "\"core_passed\":%u,\"core_total\":%u,"
        "\"optional_passed\":%u,\"optional_total\":%u,"
        "\"preos_memory_verified\":%s,\"cpu_temp_available\":%s,\"pcie_aer_available\":%s,"
        "\"reasons_overflow\":%s,\"reasons\":[",
        d->disposition ? d->disposition : "MANUAL_REVIEW",
        decision_confidence_name(d->confidence),
        d->calibration_eligible ? "true" : "false",
        d->core_passed, d->core_total, d->optional_passed, d->optional_total,
        d->preos_memory_verified ? "true" : "false",
        d->cpu_temp_available ? "true" : "false",
        d->pcie_aer_available ? "true" : "false",
        d->reasons_overflow ? "true" : "false");
    for (unsigned i = 0; i < d->reason_count; ++i) {
        char ed[256];
        json_escape(d->reasons[i].detail, ed, sizeof ed);
        ADD("%s{\"code\":\"%s\",\"domain\":\"%s\",\"severity\":\"%s\",\"detail\":\"%s\"}",
            i ? "," : "", d->reasons[i].code, d->reasons[i].domain,
            status_name(d->reasons[i].severity), ed);
    }
    ADD("],\"actions_overflow\":%s,\"actions\":[",
        d->actions_overflow ? "true" : "false");
    for (unsigned i = 0; i < d->action_count; ++i) {
        char ea[320];
        json_escape(d->actions[i], ea, sizeof ea);
        ADD("%s\"%s\"", i ? "," : "", ea);
    }
    ADD("]},\n");
    return true;
}
