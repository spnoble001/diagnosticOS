#include "events.h"
#include <inttypes.h>
#include <stdio.h>
#include <time.h>

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint64_t session_origin;
static bool session_origin_set;

void session_clock_reset(void)
{
    session_origin = mono_ms();
    session_origin_set = true;
}

uint64_t session_ms(void)
{
    uint64_t now = mono_ms();
    if (!session_origin_set) {
        session_origin = now;
        session_origin_set = true;
    }
    return now >= session_origin ? now - session_origin : 0;
}

void event_log_init(struct event_log *log)
{
    if (!log) return;
    log->count = 0;
    log->overflow = false;
}

void event_log_add(struct event_log *log, uint16_t source, uint16_t event_type,
                   uint16_t device_id, uint16_t severity,
                   uint64_t previous_value, uint64_t current_value)
{
    if (!log) return;
    if (log->count >= EVENT_CAP) {
        log->overflow = true;
        return;
    }
    log->items[log->count++] = (struct diagnostic_event){
        .timestamp_ms = session_ms(),
        .source = source,
        .event_type = event_type,
        .device_id = device_id,
        .severity = severity,
        .previous_value = previous_value,
        .current_value = current_value
    };
}

const char *event_source_name(uint16_t source)
{
    switch (source) {
    case EVT_SRC_PCIE: return "pcie";
    case EVT_SRC_SATA: return "sata";
    case EVT_SRC_STORAGE: return "storage";
    case EVT_SRC_CPU: return "cpu";
    case EVT_SRC_THERMAL: return "thermal";
    case EVT_SRC_POWER: return "power";
    case EVT_SRC_PERIPH: return "periph";
    case EVT_SRC_INTERACTIVE: return "interactive";
    default: return "unknown";
    }
}

const char *event_type_name(uint16_t event_type)
{
    switch (event_type) {
    case EVT_PCIE_AER_COR: return "pcie_aer_correctable";
    case EVT_PCIE_AER_NONFATAL: return "pcie_aer_nonfatal";
    case EVT_PCIE_AER_FATAL: return "pcie_aer_fatal";
    case EVT_PCIE_WIDTH_CHANGE: return "pcie_width_change";
    case EVT_PCIE_SPEED_CHANGE: return "pcie_speed_change";
    case EVT_PCIE_WIDTH_DEGRADED: return "pcie_width_degraded";
    case EVT_PCIE_SPEED_DEGRADED: return "pcie_speed_degraded";
    case EVT_PCIE_DEVICE_LOST: return "pcie_device_lost";
    case EVT_SATA_CRC_DELTA: return "sata_crc_delta";
    case EVT_STORAGE_READ_ERROR: return "storage_read_error";
    case EVT_THERMAL_THROTTLE: return "thermal_throttle";
    case EVT_THERMAL_ABORT: return "thermal_abort";
    case EVT_POWER_AC_CHANGE: return "power_ac_change";
    case EVT_POWER_AC_DISCHARGE: return "power_ac_discharge";
    case EVT_PCIE_AER_LOST: return "pcie_aer_lost";
    case EVT_PERIPH_FW_MISSING: return "periph_firmware_missing";
    case EVT_PERIPH_RFKILL_HARD: return "periph_rfkill_hard";
    case EVT_PERIPH_NET_INIT_FAIL: return "periph_net_init_fail";
    case EVT_INTERACTIVE_FAIL: return "interactive_check_fail";
    default: return "unknown";
    }
}

const char *event_severity_name(uint16_t severity)
{
    switch (severity) {
    case EVT_FAIL: return "FAIL";
    case EVT_WARN: return "WARN";
    default: return "INFO";
    }
}

#define ADD(...) do { int n = snprintf(out, cap, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap) return false; \
    out += n; cap -= n; } while (0)

bool event_log_json(const struct event_log *log, char *out, size_t cap)
{
    if (!cap) return false;
    *out = 0;
    if (!log || (!log->count && !log->overflow)) return true;
    ADD("  \"events\":{\"count\":%u,\"overflow\":%s,\"items\":[",
        log->count, log->overflow ? "true" : "false");
    for (unsigned i = 0; i < log->count; ++i) {
        const struct diagnostic_event *e = &log->items[i];
        ADD("%s{\"ms\":%" PRIu64 ",\"source\":\"%s\",\"type\":\"%s\","
            "\"device_id\":%u,\"severity\":\"%s\",\"prev\":%" PRIu64 ",\"curr\":%" PRIu64 "}",
            i ? "," : "", e->timestamp_ms, event_source_name(e->source),
            event_type_name(e->event_type), (unsigned)e->device_id,
            event_severity_name(e->severity), e->previous_value, e->current_value);
    }
    ADD("]},\n");
    return true;
}
