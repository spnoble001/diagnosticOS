#pragma once
#include "status.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CORR_LIMIT 16u
#define CORR_JSON_SIZE (CORR_LIMIT * 640u + 512u)

enum corr_confidence {
    CONF_LOW = 0,
    CONF_MEDIUM = 1,
    CONF_HIGH = 2
};

struct corr_finding {
    const char *code;
    const char *domains;
    enum status severity;
    enum corr_confidence confidence;
    uint64_t first_ms;
    bool has_timestamp;
    char summary[160];
    char action[160];
};

struct correlation_report {
    struct corr_finding items[CORR_LIMIT];
    unsigned count;
    bool overflow;
    enum status status;
    unsigned corroborated_faults;
    unsigned cross_domain_warnings;
};

struct assessment;
void correlate_run(struct assessment *a);
const char *corr_confidence_name(enum corr_confidence c);
bool correlate_json(const struct correlation_report *r, char *out, size_t cap);
