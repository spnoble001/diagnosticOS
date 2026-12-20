#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define CPU_LIMIT 64
#define INTEGRITY_JSON_SIZE 24576

struct cpu_result {
    int id, package, core;
    const char *type, *isa, *issue;
    uint64_t rounds, error_ms, expected, actual;
    bool mismatch;
};

struct cpu_report {
    unsigned eligible, count, completed, seconds;
    uint64_t elapsed_ms;
    int64_t peak_mc;
    bool attempted, hot, cancelled, has_peak;
    struct cpu_result rows[CPU_LIMIT];
};

size_t cpu_json(const struct cpu_report *r, char *out, size_t cap);
#ifdef CPU_TEST_HARNESS
extern int cpu_test_fault;
extern bool cpu_test_hot;
#endif
