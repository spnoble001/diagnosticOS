#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define EVENT_CAP 1024u
#define EVENT_JSON_SIZE (EVENT_CAP * 128u + 256u)

enum event_source {
    EVT_SRC_PCIE = 1,
    EVT_SRC_SATA = 2,
    EVT_SRC_STORAGE = 3,
    EVT_SRC_CPU = 4,
    EVT_SRC_THERMAL = 5,
    EVT_SRC_POWER = 6,
    EVT_SRC_PERIPH = 7,
    EVT_SRC_INTERACTIVE = 8
};

enum event_type {
    EVT_PCIE_AER_COR = 1,
    EVT_PCIE_AER_NONFATAL = 2,
    EVT_PCIE_AER_FATAL = 3,
    EVT_PCIE_WIDTH_CHANGE = 4,
    EVT_PCIE_SPEED_CHANGE = 5,
    EVT_PCIE_WIDTH_DEGRADED = 6,
    EVT_PCIE_SPEED_DEGRADED = 7,
    EVT_PCIE_DEVICE_LOST = 8,
    EVT_SATA_CRC_DELTA = 9,
    EVT_STORAGE_READ_ERROR = 10,
    EVT_THERMAL_THROTTLE = 11,
    EVT_THERMAL_ABORT = 12,
    EVT_POWER_AC_CHANGE = 13,
    EVT_POWER_AC_DISCHARGE = 14,
    EVT_PCIE_AER_LOST = 15,
    EVT_PERIPH_FW_MISSING = 16,
    EVT_PERIPH_RFKILL_HARD = 17,
    EVT_PERIPH_NET_INIT_FAIL = 18,
    EVT_INTERACTIVE_FAIL = 19
};

enum event_severity {
    EVT_INFO = 0,
    EVT_WARN = 1,
    EVT_FAIL = 2
};

struct diagnostic_event {
    uint64_t timestamp_ms;
    uint16_t source;
    uint16_t event_type;
    uint16_t device_id;
    uint16_t severity;
    uint64_t previous_value;
    uint64_t current_value;
};

struct event_log {
    struct diagnostic_event items[EVENT_CAP];
    unsigned count;
    bool overflow;
};

void session_clock_reset(void);
uint64_t session_ms(void);

void event_log_init(struct event_log *log);
void event_log_add(struct event_log *log, uint16_t source, uint16_t event_type,
                   uint16_t device_id, uint16_t severity,
                   uint64_t previous_value, uint64_t current_value);
const char *event_source_name(uint16_t source);
const char *event_type_name(uint16_t event_type);
const char *event_severity_name(uint16_t severity);
bool event_log_json(const struct event_log *log, char *out, size_t cap);
