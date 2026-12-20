#include "memcore.h"

static uint64_t splitmix64(uint64_t x)
{
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

const char *mem_pattern_name(enum mem_pattern pat)
{
    switch (pat) {
    case MEM_PAT_ADDR_OWN: return "Address";
    case MEM_PAT_ADDR_INV: return "AddressInv";
    case MEM_PAT_MOVINV_ZERO: return "MovInv0/1";
    case MEM_PAT_MOVINV_55: return "MovInv55/AA";
    case MEM_PAT_MOVINV_SEED: return "MovInvSeed";
    case MEM_PAT_PRNG: return "PRNG";
    default: return "Unknown";
    }
}

const char *mem_verdict_name(enum mem_verdict v)
{
    switch (v) {
    case MEM_PASS: return "PASS";
    case MEM_FAIL: return "FAIL";
    default: return "INCOMPLETE";
    }
}

const char *mem_policy_name(enum mem_error_policy p)
{
    return p == MEM_POLICY_COLLECT_EVIDENCE ? "CollectEvidence" : "FailFast";
}

uint64_t mem_pass_seed(uint32_t pass)
{
    return splitmix64((uint64_t)(pass + 1u) * UINT64_C(0xd6e8feb86659fd93));
}

uint64_t mem_pct_x100(uint64_t num, uint64_t den)
{
    if (!den) return 0;
    if (num >= den) return 10000u;
    /* Overflow-safe (num * 10000) / den for 64-bit byte counts. */
    uint64_t q = num / den;
    uint64_t r = num % den;
    if (r <= UINT64_MAX / 10000u)
        return q * 10000u + (r * 10000u) / den;
    return q * 10000u + (r / (den / 10000u));
}

static size_t clflush_line_size(void)
{
#if defined(__x86_64__)
    uint32_t eax = 1, ebx = 0, ecx = 0, edx = 0;
    __asm__ volatile("cpuid"
                     : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & (1u << 19))) return 0; /* CPUID.01H:EDX.CLFSH */
    size_t sz = (size_t)((ebx >> 8) & 0xFFu) * 8u;
    if (sz >= 16u && sz <= 256u && (sz & (sz - 1u)) == 0) return sz;
#endif
    return 0;
}

bool mem_clflush_supported(void)
{
    return clflush_line_size() != 0;
}

void mem_flush_cache(const volatile void *ptr, size_t bytes)
{
#if defined(__x86_64__)
    if (!ptr || !bytes) return;
    size_t stride = clflush_line_size();
    if (!stride) {
        __asm__ volatile("mfence" ::: "memory");
        return;
    }
    uintptr_t base = (uintptr_t)ptr;
    uintptr_t start = base & ~(uintptr_t)(stride - 1u);
    size_t total = (size_t)(base - start) + bytes;
    __asm__ volatile("mfence" ::: "memory");
    for (size_t off = 0; off < total; off += stride) {
        const void *line = (const void *)(start + off);
        __asm__ volatile("clflush (%0)" :: "r"(line) : "memory");
    }
    __asm__ volatile("mfence" ::: "memory");
#else
    (void)ptr;
    (void)bytes;
    __asm__ volatile("" ::: "memory");
#endif
}

uint64_t mem_pattern_word(enum mem_pattern pat, uint64_t phys_addr, uint64_t seed)
{
    switch (pat) {
    case MEM_PAT_ADDR_OWN:
        return phys_addr ^ seed ^ UINT64_C(0xa5a5a5a5a5a5a5a5);
    case MEM_PAT_ADDR_INV:
        return ~(phys_addr ^ seed ^ UINT64_C(0xa5a5a5a5a5a5a5a5));
    case MEM_PAT_MOVINV_ZERO:
        return UINT64_C(0);
    case MEM_PAT_MOVINV_55:
        return UINT64_C(0x5555555555555555);
    case MEM_PAT_MOVINV_SEED:
        return seed;
    case MEM_PAT_PRNG:
        return splitmix64(phys_addr ^ seed);
    default:
        return 0;
    }
}

static void record_mismatch(struct mem_engine_report *rep, uint64_t addr,
                            uint64_t expected, uint64_t actual,
                            enum mem_pattern pat, uint64_t seed,
                            uint32_t pass, uint64_t elapsed_ms)
{
    if (!rep) return;
    ++rep->total_errors;
    if (rep->sample_count < MEM_MAX_ERRORS) {
        rep->samples[rep->sample_count++] = (struct mem_error_sample){
            .phys_addr = addr,
            .expected = expected,
            .actual = actual,
            .xor_mask = expected ^ actual,
            .pattern = pat,
            .seed = seed,
            .pass = pass,
            .elapsed_ms = elapsed_ms
        };
    }
}

void mem_write_pattern(volatile uint64_t *p, size_t words, uint64_t phys_base,
                       enum mem_pattern pat, uint64_t seed)
{
    for (size_t i = 0; i < words; ++i)
        p[i] = mem_pattern_word(pat, phys_base + (uint64_t)i * 8u, seed);
}

static bool error_limit_reached(const struct mem_engine_report *rep,
                                const struct mem_run_config *cfg)
{
    if (!rep || !cfg || !rep->total_errors) return false;
    if (cfg->policy == MEM_POLICY_FAIL_FAST) return true;
    if (cfg->error_limit == 0) return false; /* 0 = collect all errors in pass */
    return rep->total_errors >= cfg->error_limit;
}

uint64_t mem_verify_pattern(const volatile uint64_t *p, size_t words, uint64_t phys_base,
                            enum mem_pattern pat, uint64_t seed, uint32_t pass,
                            uint64_t elapsed_ms, struct mem_engine_report *rep,
                            const struct mem_run_config *cfg)
{
    uint64_t errors = 0;
    for (size_t i = 0; i < words; ++i) {
        uint64_t addr = phys_base + (uint64_t)i * 8u;
        uint64_t expected = mem_pattern_word(pat, addr, seed);
        uint64_t actual = p[i];
        if (actual == expected) continue;
        ++errors;
        record_mismatch(rep, addr, expected, actual, pat, seed, pass, elapsed_ms);
        if (error_limit_reached(rep, cfg)) break;
    }
    return errors;
}

/* Real Moving Inversions:
 *   1. Fill all words with base_val; flush cache.
 *   2. Forward sweep (0 -> N-1): verify base_val, immediately write ~base_val.
 *   3. Flush cache.
 *   4. Reverse sweep (N-1 -> 0): verify ~base_val, immediately write base_val.
 *   5. Flush cache, final verify base_val.
 */
uint64_t mem_run_movinv(volatile uint64_t *p, size_t words, uint64_t phys_base,
                        enum mem_pattern pat, uint64_t base_val, uint64_t seed,
                        uint32_t pass, const struct mem_run_config *cfg,
                        const struct mem_ops *ops, uint64_t t0,
                        struct mem_engine_report *rep)
{
    uint64_t inv_val = ~base_val;
    uint64_t errors = 0;
    size_t bytes = words * sizeof(uint64_t);
    bool flush_cache = cfg && cfg->flush_cache;

    /* Phase 1: initial fill. */
    for (size_t i = 0; i < words; ++i) p[i] = base_val;
    if (flush_cache) mem_flush_cache(p, bytes);
    else __asm__ volatile("" ::: "memory");

    if (ops && ops->poll_cancel && ops->poll_cancel(ops->ctx)) {
        if (rep) rep->interrupted = true;
        return errors;
    }
    if (ops && ops->before_verify)
        ops->before_verify(ops->ctx, phys_base, bytes, p, pat, pass);

    /* Phase 2: forward verify-then-invert sweep. */
    uint64_t elapsed = (ops && ops->now_ms) ? (ops->now_ms(ops->ctx) - t0) : 0;
    for (size_t i = 0; i < words; ++i) {
        uint64_t actual = p[i];
        if (actual != base_val) {
            ++errors;
            record_mismatch(rep, phys_base + (uint64_t)i * 8u, base_val, actual,
                            pat, seed, pass, elapsed);
            if (error_limit_reached(rep, cfg)) return errors;
        }
        p[i] = inv_val;
    }

    if (flush_cache) mem_flush_cache(p, bytes);
    else __asm__ volatile("" ::: "memory");

    if (ops && ops->poll_cancel && ops->poll_cancel(ops->ctx)) {
        if (rep) rep->interrupted = true;
        return errors;
    }

    /* Phase 3: reverse verify-then-restore sweep. */
    elapsed = (ops && ops->now_ms) ? (ops->now_ms(ops->ctx) - t0) : 0;
    for (size_t i = words; i > 0; --i) {
        size_t idx = i - 1u;
        uint64_t actual = p[idx];
        if (actual != inv_val) {
            ++errors;
            record_mismatch(rep, phys_base + (uint64_t)idx * 8u, inv_val, actual,
                            pat, seed, pass, elapsed);
            if (error_limit_reached(rep, cfg)) return errors;
        }
        p[idx] = base_val;
    }

    if (flush_cache) mem_flush_cache(p, bytes);
    else __asm__ volatile("" ::: "memory");

    if (ops && ops->poll_cancel && ops->poll_cancel(ops->ctx)) {
        if (rep) rep->interrupted = true;
        return errors;
    }

    /* Phase 4: final verify. */
    elapsed = (ops && ops->now_ms) ? (ops->now_ms(ops->ctx) - t0) : 0;
    for (size_t i = 0; i < words; ++i) {
        uint64_t actual = p[i];
        if (actual != base_val) {
            ++errors;
            record_mismatch(rep, phys_base + (uint64_t)i * 8u, base_val, actual,
                            pat, seed, pass, elapsed);
            if (error_limit_reached(rep, cfg)) return errors;
        }
    }
    return errors;
}

void mem_report_init(struct mem_engine_report *rep)
{
    if (!rep) return;
    uint8_t *b = (uint8_t *)rep;
    for (size_t i = 0; i < sizeof *rep; ++i) b[i] = 0;
}

void mem_report_account_untested_eligible(struct mem_engine_report *rep, uint64_t base,
                                          uint64_t bytes, uint32_t region_type, const char *reason)
{
    if (!rep || !bytes) return;
    rep->initial_eligible_bytes += bytes;
    mem_report_add_excluded(rep, base, bytes, region_type, reason);
}

bool mem_report_add_eligible(struct mem_engine_report *rep, uint64_t base, uint64_t bytes)
{
    if (!rep || !bytes) return false;
    rep->initial_eligible_bytes += bytes;
    uint64_t off = 0;
    while (off < bytes) {
        uint64_t chunk = bytes - off;
        if (chunk > MEM_CHUNK_BYTES) chunk = MEM_CHUNK_BYTES;
        if (rep->eligible_count >= MEM_MAX_RANGES) {
            uint64_t rem = bytes - off;
            rep->eligible_overflow = true;
            rep->overflow_bytes += rem;
            mem_report_add_excluded(rep, base + off, rem, 7, "range_table_overflow");
            return false;
        }
        rep->eligible[rep->eligible_count++] = (struct mem_range){
            .base = base + off,
            .bytes = chunk,
            .tested_once = false,
            .passes_completed = 0
        };
        rep->planned_bytes += chunk;
        off += chunk;
    }
    return true;
}

void mem_report_add_excluded(struct mem_engine_report *rep, uint64_t base, uint64_t bytes,
                             uint32_t region_type, const char *reason)
{
    if (!rep || !bytes) return;
    if (rep->excluded_count >= MEM_MAX_EXCLUDED) {
        rep->excluded_overflow = true;
        return;
    }
    rep->excluded[rep->excluded_count++] = (struct mem_excluded){
        .base = base,
        .bytes = bytes,
        .region_type = region_type,
        .reason = reason ? reason : "excluded"
    };
}

void mem_sort_eligible(struct mem_engine_report *rep)
{
    if (!rep || rep->eligible_count < 2) return;
    for (size_t i = 1; i < rep->eligible_count; ++i) {
        struct mem_range key = rep->eligible[i];
        size_t j = i;
        while (j > 0 && rep->eligible[j - 1].base > key.base) {
            rep->eligible[j] = rep->eligible[j - 1];
            --j;
        }
        rep->eligible[j] = key;
    }
}

size_t mem_alternating_index(size_t step, size_t count)
{
    if (!count || step >= count) return 0;
    if ((step & 1u) == 0) return step / 2u;
    return count - 1u - (step / 2u);
}

enum mem_verdict mem_compute_verdict(const struct mem_engine_report *rep)
{
    if (!rep) return MEM_INCOMPLETE;
    if (rep->total_errors > 0) return MEM_FAIL;
    if (rep->interrupted || rep->initial_eligible_bytes == 0 || rep->eligible_overflow ||
        rep->alloc_failures > 0 || rep->planned_passes == 0 ||
        rep->completed_passes < rep->planned_passes ||
        rep->unique_tested_bytes < rep->initial_eligible_bytes)
        return MEM_INCOMPLETE;
    return MEM_PASS;
}

enum mem_verdict mem_engine_run(struct mem_engine_report *rep, const struct mem_ops *ops,
                                const struct mem_run_config *cfg)
{
    if (!rep || !ops || !cfg || !ops->claim_range || !ops->release_range)
        return MEM_INCOMPLETE;

    rep->planned_passes = cfg->passes;
    rep->completed_passes = 0;
    rep->policy = cfg->policy;
    uint64_t t0 = ops->now_ms ? ops->now_ms(ops->ctx) : 0;

    if (!rep->eligible_count || !cfg->passes) {
        rep->elapsed_ms = 0;
        return mem_compute_verdict(rep);
    }

    mem_sort_eligible(rep);

    for (uint32_t pass = 0; pass < cfg->passes; ++pass) {
        uint64_t seed = mem_pass_seed(pass);
        bool pass_complete = true;

        for (size_t step = 0; step < rep->eligible_count; ++step) {
            if (ops->poll_cancel && ops->poll_cancel(ops->ctx)) {
                rep->interrupted = true;
                pass_complete = false;
                break;
            }

            size_t idx = mem_alternating_index(step, rep->eligible_count);
            struct mem_range *r = &rep->eligible[idx];
            volatile uint64_t *ptr = NULL;

            if (!ops->claim_range(ops->ctx, r->base, r->bytes, &ptr) || !ptr) {
                ++rep->alloc_failures;
                mem_report_add_excluded(rep, r->base, r->bytes, 0, "allocate_failed");
                pass_complete = false;
                continue;
            }

            size_t words = (size_t)(r->bytes / sizeof(uint64_t));
            bool range_done = true;

            for (enum mem_pattern pat = MEM_PAT_ADDR_OWN; pat < MEM_PAT_COUNT; ++pat) {
                uint64_t elapsed = ops->now_ms ? (ops->now_ms(ops->ctx) - t0) : 0;
                if (ops->on_progress) {
                    struct mem_progress prog = {
                        .range_base = r->base,
                        .range_bytes = r->bytes,
                        .pattern = pat,
                        .pass = pass + 1u,
                        .planned_passes = cfg->passes,
                        .elapsed_ms = elapsed,
                        .total_errors = rep->total_errors,
                        .unique_tested_bytes = rep->unique_tested_bytes,
                        .initial_eligible_bytes = rep->initial_eligible_bytes
                    };
                    ops->on_progress(ops->ctx, &prog);
                }

                if (pat == MEM_PAT_MOVINV_ZERO || pat == MEM_PAT_MOVINV_55 ||
                    pat == MEM_PAT_MOVINV_SEED) {
                    uint64_t base_val = pat == MEM_PAT_MOVINV_ZERO ? UINT64_C(0) :
                                        pat == MEM_PAT_MOVINV_55 ? UINT64_C(0x5555555555555555) :
                                        seed;
                    mem_run_movinv(ptr, words, r->base, pat, base_val, seed, pass + 1u,
                                   cfg, ops, t0, rep);
                } else {
                    mem_write_pattern(ptr, words, r->base, pat, seed);
                    if (cfg->flush_cache) mem_flush_cache(ptr, (size_t)r->bytes);
                    else __asm__ volatile("" ::: "memory");

                    if (ops->before_verify)
                        ops->before_verify(ops->ctx, r->base, r->bytes, ptr, pat, pass + 1u);

                    uint64_t elapsed_v = ops->now_ms ? (ops->now_ms(ops->ctx) - t0) : 0;
                    mem_verify_pattern(ptr, words, r->base, pat, seed,
                                       pass + 1u, elapsed_v, rep, cfg);
                }

                if (rep->interrupted) {
                    range_done = false;
                    pass_complete = false;
                    break;
                }
                if (error_limit_reached(rep, cfg)) {
                    range_done = false; /* Verification can stop inside the final pattern. */
                    pass_complete = false;
                    break;
                }
                if (ops->poll_cancel && ops->poll_cancel(ops->ctx)) {
                    rep->interrupted = true;
                    range_done = false;
                    pass_complete = false;
                    break;
                }
            }

            ops->release_range(ops->ctx, r->base, r->bytes, ptr);

            if (range_done) {
                ++r->passes_completed;
                if (!r->tested_once) {
                    r->tested_once = true;
                    rep->unique_tested_bytes += r->bytes;
                }
            }
            if (rep->interrupted || error_limit_reached(rep, cfg))
                break;
        }

        if (pass_complete)
            ++rep->completed_passes;
        if (rep->interrupted || error_limit_reached(rep, cfg))
            break;
    }

    rep->elapsed_ms = ops->now_ms ? (ops->now_ms(ops->ctx) - t0) : 0;
    return mem_compute_verdict(rep);
}
