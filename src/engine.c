#include "engine.h"
#include "output.h"
#include "ram.h"

const char *status_name(enum status result)
{
    switch (result) {
    case PASS: return "PASS";
    case WARN: return "WARN";
    case FAIL: return "FAIL";
    default: return "N/A";
    }
}

void record(struct summary *s, enum status result)
{
    switch (result) {
    case PASS: ++s->passes; break;
    case FAIL: ++s->failures; break;
    case WARN: ++s->warnings; break;
    default: ++s->missing; break;
    }
}

unsigned score(const struct summary *s)
{
    if (s->memory_failed) return 0;
    uint64_t penalty = 25ULL * s->failures + 7ULL * s->warnings;
    return penalty >= 100 ? 0 : 100 - (unsigned)penalty;
}

const char *verdict(const struct summary *s)
{
    if (s->memory_failed || s->failures) return "NEEDS REPAIR";
    if (s->missing || (!s->passes && !s->warnings)) return "INCOMPLETE";
    return s->warnings ? "READY WITH WARNINGS" : "PASS";
}

struct summary coverage(const struct assessment *a)
{
    struct summary s = {0};
    enum status states[] = {a->cpu, a->memory, a->storage, a->battery,
                            a->thermal, a->performance, a->pcie, a->corporate};
    for (size_t i = 0; i < sizeof states / sizeof states[0]; ++i)
        record(&s, states[i]);
    return s;
}

void assessment_init(struct assessment *a)
{
    if (!a) return;
    *a = (struct assessment){
        .cpu = UNAVAILABLE,
        .memory = UNAVAILABLE,
        .linux_memory = UNAVAILABLE,
        .storage = UNAVAILABLE,
        .battery = UNAVAILABLE,
        .thermal = UNAVAILABLE,
        .performance = UNAVAILABLE,
        .pcie = UNAVAILABLE,
        .corporate = UNAVAILABLE,
        .periph = {.status = UNAVAILABLE},
        .bench_ac_state = -1
    };
    interactive_init(&a->interactive);
}

int express_run(struct summary *out, struct assessment *a)
{
    struct summary s = {0};
    struct cpu_report local;
    enum status cpu = cpu_integrity(a ? &a->integrity : &local, 0);
    record(&s, cpu);
    if (a) a->cpu = cpu;

    int ram = test_ram(8);
    enum status mem_st = ram == 0 ? PASS : ram == 1 ? FAIL : UNAVAILABLE;
    if (a) {
        merge_memory(a, mem_st);
        mem_st = a->memory;
    }
    if (mem_st == FAIL) s.memory_failed = true;
    record(&s, mem_st);

    struct summary st_only = {0};
    struct storage_report fallback;
    enum status storage = assess_storage(&st_only, a ? &a->drives : &fallback,
                                         mem_st == FAIL || cpu == FAIL ? PASSIVE : SAFE,
                                         a ? &a->bus : NULL, a ? &a->events : NULL);
    s.passes += st_only.passes;
    s.warnings += st_only.warnings;
    s.failures += st_only.failures;
    s.missing += st_only.missing;
    if (a) a->storage = storage;
    report("Express: %s | pass=%u warn=%u fail=%u unavailable=%u\n",
           verdict(&s), s.passes, s.warnings, s.failures, s.missing);
    if (!s.missing || s.memory_failed)
        report("Express score: %u/100%s\n", score(&s),
               s.memory_failed ? " (overridden by confirmed RAM error)" : "");
    if (out) *out = s;
    return (s.memory_failed || s.failures) ? 1 : s.missing ? 2 : s.warnings ? 3 : 0;
}

int express(void)
{
    return express_run(NULL, NULL);
}
