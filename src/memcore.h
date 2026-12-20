#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum mem_pattern {
    MEM_PAT_ADDR_OWN = 0,
    MEM_PAT_ADDR_INV,
    MEM_PAT_MOVINV_ZERO,
    MEM_PAT_MOVINV_55,
    MEM_PAT_MOVINV_SEED,
    MEM_PAT_PRNG,
    MEM_PAT_COUNT
};

enum mem_verdict {
    MEM_PASS = 0,
    MEM_INCOMPLETE = 1,
    MEM_FAIL = 2
};

enum mem_error_policy {
    MEM_POLICY_FAIL_FAST = 0,
    MEM_POLICY_COLLECT_EVIDENCE = 1
};

enum {
    MEM_MAX_RANGES = 2048,
    MEM_MAX_EXCLUDED = 256,
    MEM_MAX_ERRORS = 64,
    MEM_CHUNK_BYTES = 64u * 1024u * 1024u
};

struct mem_range {
    uint64_t base;
    uint64_t bytes;
    bool tested_once;
    uint32_t passes_completed;
};

struct mem_excluded {
    uint64_t base;
    uint64_t bytes;
    uint32_t region_type;
    const char *reason;
};

struct mem_error_sample {
    uint64_t phys_addr;
    uint64_t expected;
    uint64_t actual;
    uint64_t xor_mask;
    enum mem_pattern pattern;
    uint64_t seed;
    uint32_t pass;
    uint64_t elapsed_ms;
};

struct mem_progress {
    uint64_t range_base;
    uint64_t range_bytes;
    enum mem_pattern pattern;
    uint32_t pass;
    uint32_t planned_passes;
    uint64_t elapsed_ms;
    uint64_t total_errors;
    uint64_t unique_tested_bytes;
    uint64_t initial_eligible_bytes;
};

struct mem_engine_report {
    struct mem_range eligible[MEM_MAX_RANGES];
    size_t eligible_count;
    bool eligible_overflow;
    uint64_t overflow_bytes;

    struct mem_excluded excluded[MEM_MAX_EXCLUDED];
    size_t excluded_count;
    bool excluded_overflow;

    uint64_t installed_ram_bytes;
    uint64_t initial_eligible_bytes;
    uint64_t planned_bytes;
    uint64_t unique_tested_bytes;

    uint32_t planned_passes;
    uint32_t completed_passes;
    uint64_t elapsed_ms;
    uint32_t alloc_failures;
    bool interrupted;
    enum mem_error_policy policy;

    uint64_t total_errors;
    struct mem_error_sample samples[MEM_MAX_ERRORS];
    size_t sample_count;
};

struct mem_run_config {
    uint32_t passes;
    enum mem_error_policy policy;
    uint64_t error_limit;
    bool flush_cache;
};

struct mem_ops {
    void *ctx;
    bool (*claim_range)(void *ctx, uint64_t phys_base, uint64_t bytes,
                        volatile uint64_t **ptr_out);
    void (*release_range)(void *ctx, uint64_t phys_base, uint64_t bytes,
                          volatile uint64_t *ptr);
    uint64_t (*now_ms)(void *ctx);
    bool (*poll_cancel)(void *ctx);
    void (*on_progress)(void *ctx, const struct mem_progress *p);
    void (*before_verify)(void *ctx, uint64_t phys_base, uint64_t bytes,
                          volatile uint64_t *ptr, enum mem_pattern pat, uint32_t pass);
};

const char *mem_pattern_name(enum mem_pattern pat);
const char *mem_verdict_name(enum mem_verdict v);
const char *mem_policy_name(enum mem_error_policy p);
uint64_t mem_pattern_word(enum mem_pattern pat, uint64_t phys_addr, uint64_t seed);
uint64_t mem_pass_seed(uint32_t pass);
uint64_t mem_pct_x100(uint64_t num, uint64_t den);

bool mem_clflush_supported(void);
void mem_flush_cache(const volatile void *ptr, size_t bytes);
void mem_write_pattern(volatile uint64_t *p, size_t words, uint64_t phys_base,
                       enum mem_pattern pat, uint64_t seed);
uint64_t mem_verify_pattern(const volatile uint64_t *p, size_t words, uint64_t phys_base,
                            enum mem_pattern pat, uint64_t seed, uint32_t pass,
                            uint64_t elapsed_ms, struct mem_engine_report *rep,
                            const struct mem_run_config *cfg);
uint64_t mem_run_movinv(volatile uint64_t *p, size_t words, uint64_t phys_base,
                        enum mem_pattern pat, uint64_t base_val, uint64_t seed,
                        uint32_t pass, const struct mem_run_config *cfg,
                        const struct mem_ops *ops, uint64_t t0,
                        struct mem_engine_report *rep);

void mem_report_init(struct mem_engine_report *rep);
void mem_report_account_untested_eligible(struct mem_engine_report *rep, uint64_t base,
                                          uint64_t bytes, uint32_t region_type, const char *reason);
bool mem_report_add_eligible(struct mem_engine_report *rep, uint64_t base, uint64_t bytes);
void mem_report_add_excluded(struct mem_engine_report *rep, uint64_t base, uint64_t bytes,
                             uint32_t region_type, const char *reason);
void mem_sort_eligible(struct mem_engine_report *rep);
size_t mem_alternating_index(size_t step, size_t count);

enum mem_verdict mem_compute_verdict(const struct mem_engine_report *rep);
enum mem_verdict mem_engine_run(struct mem_engine_report *rep, const struct mem_ops *ops,
                                const struct mem_run_config *cfg);
