#define _GNU_SOURCE
#include "engine.h"
#include "audit.h"
#include "output.h"
#include "ui.h"
#include <cpuid.h>
#include <immintrin.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef CPU_TEST_HARNESS
#ifdef CPU_QEMU_FAULT
int cpu_test_fault = 2;
#else
int cpu_test_fault = -1;
#endif
bool cpu_test_hot;
#endif

static uint64_t clock_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int topology(int cpu, const char *name)
{
    char path[160];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/%s", cpu, name);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int id;
    if (fscanf(f, "%d", &id) != 1) id = -1;
    fclose(f);
    return id;
}

enum isa { SSE2, AVX, AVX2 };

__attribute__((target("xsave")))
static bool ymm_enabled(void)
{
    return (_xgetbv(0) & 6) == 6;
}

/* Query after pinning. Do not enable AVX globally in the build. */
static enum isa features(struct cpu_result *row)
{
    unsigned a, b, c, d;
    unsigned vendor;
    if (__get_cpuid_max(0, &vendor) >= 0x1a && vendor == signature_INTEL_ebx &&
        __get_cpuid_count(0x1a, 0, &a, &b, &c, &d)) {
        if ((a >> 24) == 0x40) row->type = "P";
        if ((a >> 24) == 0x20) row->type = "E";
    }
    if (!__get_cpuid(1, &a, &b, &c, &d) || !(c & bit_OSXSAVE) ||
        !(c & bit_AVX) || !ymm_enabled()) return SSE2;
    return __get_cpuid_count(7, 0, &a, &b, &c, &d) && (b & bit_AVX2) ? AVX2 : AVX;
}

/* Each implementation is checked against scalar results with exact arithmetic. */
__attribute__((target("avx"), noinline))
static void avx_work(double *dst, const double *src)
{
    __m256d x = _mm256_loadu_pd(src);
    for (unsigned i = 0; i < 32; ++i)
        x = _mm256_add_pd(x, _mm256_mul_pd(_mm256_loadu_pd(src), _mm256_set1_pd(0.5)));
    _mm256_storeu_pd(dst, x);
}

__attribute__((target("avx2"), noinline))
static void avx2_work(uint32_t *dst, const uint32_t *src)
{
    __m256i x = _mm256_loadu_si256((const __m256i *)src);
    for (unsigned i = 0; i < 16; ++i)
        x = _mm256_mullo_epi32(x, _mm256_set1_epi32(3));
    _mm256_storeu_si256((__m256i *)dst, x);
}

static uint64_t bits(double x)
{
    uint64_t u;
    memcpy(&u, &x, sizeof u);
    return u;
}

static bool check(struct cpu_result *r, const char *stage, uint64_t expected, uint64_t actual)
{
    if (actual == expected) return true;
    r->issue = stage;
    r->expected = expected;
    r->actual = actual;
    r->mismatch = true;
    return false;
}

static bool arithmetic(struct cpu_result *r, enum isa isa, uint32_t seed)
{
    volatile uint64_t start = (seed & 1) ? UINT64_C(0x123456789abcdef0) : UINT64_C(0xfedcba9876543210);
    uint64_t x = start;
    for (unsigned i = 0; i < 1024; ++i)
        x = (((x << 13) | (x >> 51)) ^ i) * UINT64_C(0x9e3779b97f4a7c15);
#ifdef CPU_TEST_HARNESS
    if (cpu_test_fault == r->id) x ^= 1;
#endif
    if (!check(r, "integer", (seed & 1) ? UINT64_C(0x6b6403a8adcf9d3a) :
               UINT64_C(0xec241d58f6f75efe), x)) return false;

    unsigned n = 128 + (seed & 255);
    double sum = 0;
    for (unsigned i = 1; i <= n; i++) sum += (double)i * i;
    if (!check(r, "floating_point", bits((double)(n*(n+1)*(2*n+1)/6)), bits(sum))) return false;

    uint32_t src[8], dst[8];
    for (unsigned i = 0; i < 8; i++) src[i] = seed + i*197u;
    __m128i v = _mm_loadu_si128((const __m128i *)src);
    for (unsigned i = 0; i < 32; i++) v = _mm_add_epi32(v, _mm_set1_epi32(13));
    _mm_storeu_si128((__m128i *)dst, v);
    for (unsigned i = 0; i < 4; ++i)
        if (!check(r, "sse2", src[i] + 416u, dst[i])) return false;
    if (isa >= AVX) {
        double in[4], out[4];
        for (unsigned i = 0; i < 4; i++) in[i] = src[i];
        avx_work(out, in);
        for (unsigned i = 0; i < 4; i++)
            if (!check(r, "avx", bits(in[i]*17.0), bits(out[i]))) return false;
    }
    if (isa >= AVX2) {
        avx2_work(dst, src);
        for (unsigned i = 0; i < 8; i++)
            if (!check(r, "avx2", src[i]*43046721u, dst[i])) return false;
    }
    return true;
}

/* Working sets exercise the cache/memory path, not an isolated cache level. */
static bool working_set(struct cpu_result *r, volatile uint64_t *p, size_t words, uint64_t salt)
{
    for (size_t i = 0; i < words; i++) p[i] = (i * UINT64_C(0xd6e8feb86659fd93)) ^ salt;
    for (size_t j = 0; j < words; j++) {
        size_t i = (j * 17) & (words - 1);
        uint64_t value = p[i];
        if (value != ((i * UINT64_C(0xd6e8feb86659fd93)) ^ salt))
            return check(r, "cache_memory", (i * UINT64_C(0xd6e8feb86659fd93)) ^ salt, value);
    }
    return true;
}

struct control {
    atomic_bool stop;
    atomic_uint done;
    uint64_t start;
    bool timed;
};

struct worker {
    struct control *ctl;
    struct cpu_result *row;
};

static void *run_cpu(void *arg)
{
    struct worker *w = arg;
    struct control *ctl = w->ctl;
    struct cpu_result *r = w->row;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(r->id, &set);
    if (sched_setaffinity(0, sizeof set, &set) || sched_getcpu() != r->id) {
        r->issue = "affinity";
        goto done;
    }
    r->package = topology(r->id, "physical_package_id");
    r->core = topology(r->id, "core_id");
    enum isa isa = features(r);
    r->isa = isa == AVX2 ? "AVX2" : isa == AVX ? "AVX" : "SSE2";
    uint64_t *buf = malloc(ctl->timed ? 2097152 : 262144);
    if (!buf) {
        r->issue = "allocation";
        goto done;
    }
    while (!atomic_load_explicit(&ctl->stop, memory_order_relaxed)) {
        uint32_t seed = (uint32_t)r->rounds + r->id*65537u;
        bool ok = true;
        for (unsigned i = 0; i < (ctl->timed ? 512u : 32u) && ok; i++) {
            if ((i & 15u) == 0 && atomic_load_explicit(&ctl->stop, memory_order_relaxed))
                break;
            ok = arithmetic(r, isa, seed+i);
        }
        if (ok && !atomic_load_explicit(&ctl->stop, memory_order_relaxed))
            ok = working_set(r, buf, 4096, seed);
        if (ok && !atomic_load_explicit(&ctl->stop, memory_order_relaxed))
            ok = working_set(r, buf, 32768, ~seed);
        if (ok && ctl->timed && !atomic_load_explicit(&ctl->stop, memory_order_relaxed))
            ok = working_set(r, buf, 262144, seed);
        if (!ok) {
            r->error_ms = clock_ms() - ctl->start;
            atomic_store(&ctl->stop, true);
            break;
        }
        if (atomic_load_explicit(&ctl->stop, memory_order_relaxed))
            break;
        if (sched_getcpu() != r->id) {
            r->issue = "affinity";
            break;
        }
        ++r->rounds;
        if (!ctl->timed) break;
    }
    free(buf);
done:
    atomic_fetch_add(&ctl->done, 1);
    return NULL;
}

static bool temperature(struct cpu_report *r, int64_t *mc)
{
#ifdef CPU_TEST_HARNESS
    if (!cpu_test_hot) return false;
    *mc = THERMAL_ABORT_MC;
#else
    if (!read_cpu_temp_mc(mc)) return false;
#endif
    if (!r->has_peak || *mc > r->peak_mc) {
        r->peak_mc = *mc;
        r->has_peak = true;
    }
    if (*mc >= cpu_limit_mc()) r->hot = true;
    return true;
}

static const char *outcome(const struct cpu_report *r, const struct cpu_result *row)
{
    if (row->mismatch) return "FAIL";
    if (row->issue || !row->rounds || r->cancelled || r->hot ||
        r->elapsed_ms < (uint64_t)r->seconds*1000) return "INCOMPLETE";
    return "PASS";
}

enum status cpu_integrity(struct cpu_report *r, unsigned seconds)
{
    *r = (struct cpu_report){.attempted = true, .seconds = seconds};
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof allowed, &allowed) != 0 || !CPU_COUNT(&allowed)) {
        report("CPU N/A | cannot enumerate allowed logical CPUs\n");
        return UNAVAILABLE;
    }
    r->eligible = CPU_COUNT(&allowed);
    struct control ctl = {.start = clock_ms(), .timed = seconds != 0};
    struct worker workers[CPU_LIMIT];
    pthread_t threads[CPU_LIMIT];
    bool started[CPU_LIMIT] = {0};
    unsigned active = 0;
    int64_t temp = 0;
    if (seconds) ui_flush_input();
    temperature(r, &temp);
    report("CPU integrity | logical CPUs=%u | duration=%u s | %s\n",
           r->eligible, seconds, seconds ? "continuous" : "quick");
    if (r->eligible > CPU_LIMIT)
        report("CPU note: %u logical CPUs exceed build limit (%u); coverage will be incomplete\n",
               r->eligible, (unsigned)CPU_LIMIT);
    if (r->hot) {
        report("CPU N/A | thermal stop before load (CPU safety limit)\n");
        return UNAVAILABLE;
    }
    for (int i = 0; i < CPU_SETSIZE && r->count < CPU_LIMIT; ++i) {
        if (!CPU_ISSET(i, &allowed)) continue;
        unsigned j = r->count++;
        struct cpu_result *row = &r->rows[j];
        *row = (struct cpu_result){.id=i, .package=-1, .core=-1, .type="unknown", .isa="N/A"};
        workers[j] = (struct worker){&ctl, row};
        if (!pthread_create(&threads[j], NULL, run_cpu, &workers[j])) {
            started[j] = true;
            active++;
        } else row->issue = "thread";
    }
    uint64_t next = 0;
    while (atomic_load(&ctl.done) < active && !atomic_load(&ctl.stop)) {
        uint64_t elapsed = clock_ms() - ctl.start;
        if (elapsed >= next) {
            bool known = temperature(r, &temp);
            if (r->hot) break;
            if (seconds) ui_tick(elapsed/1000 > seconds ? seconds : elapsed/1000,
                                 seconds, known, temp);
            next = elapsed + 250;
        }
        if (seconds && elapsed >= (uint64_t)seconds*1000) break;
        if (seconds && ui_test_cancel()) { r->cancelled = true; break; }
        usleep(seconds ? 25000 : 2000);
    }
    atomic_store(&ctl.stop, true);
    for (unsigned i = 0; i < r->count; ++i)
        if (started[i]) pthread_join(threads[i], NULL);
    r->elapsed_ms = clock_ms() - ctl.start;
    temperature(r, &temp);
    bool failed = false;
    for (unsigned i = 0; i < r->count; i++) {
        struct cpu_result *row = &r->rows[i];
        const char *result = outcome(r,row);
        if (!strcmp(result, "PASS")) ++r->completed;
        report("CPU %d | package=%d core=%d type=%s | %s | rounds=%" PRIu64 " | %s%s%s\n",
               row->id, row->package, row->core, row->type, row->isa, row->rounds,
               result, row->issue ? " " : "", row->issue ? row->issue : "");
        if (row->mismatch) {
            failed = true;
            report("Mismatch CPU %d at %" PRIu64 " ms: %s expected=%016" PRIx64
                   " actual=%016" PRIx64 "\n", row->id, row->error_ms,
                   row->issue, row->expected, row->actual);
        }
    }
    enum status st = failed ? FAIL : r->completed == r->eligible ? PASS : UNAVAILABLE;
    report("CPU %s | integrity=%u/%u | elapsed=%" PRIu64 " ms | %s\n", status_name(st),
           r->completed, r->eligible, r->elapsed_ms,
           r->hot ? "thermal stop" : r->cancelled ? "cancelled" :
           failed ? "mismatch" : st == PASS ? "complete" : "incomplete");
    if (r->has_peak) report("CPU integrity peak: %" PRId64 " mC\n", r->peak_mc);
    else report("CPU integrity temperature: N/A\n");
    return st;
}

size_t cpu_json(const struct cpu_report *r, char *out, size_t cap)
{
    if (!cap || r->count > CPU_LIMIT) return 0;
    size_t used = 0;
#define APPEND(...) do { int n = snprintf(out+used, cap-used, __VA_ARGS__); \
    if (n < 0 || (size_t)n >= cap-used) return 0; \
    used += (size_t)n; } while (0)
    APPEND("  \"cpu_integrity\": {\"mode\":\"%s\",\"requested_s\":%u,\"elapsed_ms\":%" PRIu64
           ",\"eligible\":%u,\"passed\":%u,\"cancelled\":%s,\"thermal_stop\":%s,\"peak_mc\":",
           r->seconds ? "continuous" : "quick", r->seconds, r->elapsed_ms,
           r->eligible, r->completed, r->cancelled ? "true" : "false", r->hot ? "true" : "false");
    if (r->has_peak) APPEND("%" PRId64, r->peak_mc);
    else APPEND("null");
    APPEND(",\"logical_cpus\":[");
    for (unsigned i = 0; i < r->count; ++i) {
        const struct cpu_result *row = &r->rows[i];
        APPEND("%s{\"id\":%d,\"package\":%d,\"core\":%d,\"type\":\"%s\",\"simd\":\"%s\","
               "\"rounds\":%" PRIu64 ",\"status\":\"%s\"", i ? "," : "", row->id, row->package,
               row->core, row->type, row->isa, row->rounds, outcome(r,row));
        if (row->issue) APPEND(",\"issue\":\"%s\"",row->issue);
        if (row->mismatch)
            APPEND(",\"error_ms\":%" PRIu64 ",\"expected\":\"%016" PRIx64
                   "\",\"actual\":\"%016" PRIx64 "\"",row->error_ms,row->expected,row->actual);
        APPEND("}");
    }
    APPEND("]},\n");
#undef APPEND
    return used;
}
