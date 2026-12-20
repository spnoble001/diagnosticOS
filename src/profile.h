#pragma once
#include "engine.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BENCHMARK_VERSION "diag-mc-v2"
#define MAX_REF_PROFILES 64

struct ref_profile {
    char id[64];
    char bench_version[24];
    char cpu_substr[64];
    char vendor_substr[64];
    char board_substr[64];
    char ac_state[16]; /* "ac", "battery", "any" */
    unsigned workers;
    unsigned duration_s;
    unsigned sample_count;
    char provenance[64];
    uint64_t p10_sustained;
    uint64_t p50_sustained;
    uint64_t p90_sustained;
    unsigned p10_retention;
    unsigned p50_retention;
};

struct bench_context {
    const char *bench_version;
    const char *cpu_model;
    const char *vendor;
    const char *board;
    int ac_state; /* 1 = ac, 0 = battery, -1 = unknown */
    unsigned workers;
    unsigned duration_s;
    uint64_t sustained_rate;
    unsigned retention_pct;
    bool has_retention;
};

bool profile_parse_line(const char *line, struct ref_profile *out);
size_t profile_load_file(const char *path, struct ref_profile *out, size_t max_count);
const struct ref_profile *profile_match(const struct ref_profile *profiles, size_t count,
                                        const struct bench_context *ctx);
enum status profile_eval_perf(const struct ref_profile *p, uint64_t sustained_rate,
                              unsigned retention_pct, bool has_retention);
enum status profile_compare_and_report(const char *path, const struct bench_context *ctx);
