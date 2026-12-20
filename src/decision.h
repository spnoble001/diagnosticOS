#pragma once
#include "status.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DEC_MAX_REASONS 16u
#define DEC_MAX_ACTIONS 8u
#define DECISION_JSON_SIZE (DEC_MAX_REASONS * 320u + DEC_MAX_ACTIONS * 352u + 512u)

enum decision_confidence {
    DEC_CONF_LOW = 0,
    DEC_CONF_MEDIUM = 1,
    DEC_CONF_HIGH = 2
};

struct decision_reason {
    const char *code;
    const char *domain;
    enum status severity;
    char detail[128];
};

struct decision_report {
    bool evaluated;
    const char *disposition;
    enum decision_confidence confidence;
    bool calibration_eligible;
    unsigned core_passed;
    unsigned core_total;
    unsigned optional_passed;
    unsigned optional_total;
    bool preos_memory_verified;
    bool cpu_temp_available;
    bool pcie_aer_available;
    struct decision_reason reasons[DEC_MAX_REASONS];
    unsigned reason_count;
    bool reasons_overflow;
    char actions[DEC_MAX_ACTIONS][160];
    unsigned action_count;
    bool actions_overflow;
};

struct assessment;
void decision_run(struct assessment *a);
const char *decision_confidence_name(enum decision_confidence c);
bool decision_json(const struct decision_report *d, char *out, size_t cap);
