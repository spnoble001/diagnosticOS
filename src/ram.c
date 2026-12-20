#include "memcore.h"
#include "output.h"
#include "ram.h"
#include <inttypes.h>
#include <sys/mman.h>

uint64_t ram_word(enum pattern pattern, size_t i, uintptr_t address)
{
    switch (pattern) {
    case ZERO: return mem_pattern_word(MEM_PAT_MOVINV_ZERO, address, 0);
    case ONES: return ~mem_pattern_word(MEM_PAT_MOVINV_ZERO, address, 0);
    case CHECK55: return mem_pattern_word(MEM_PAT_MOVINV_55, address, 0);
    case CHECKAA: return ~mem_pattern_word(MEM_PAT_MOVINV_55, address, 0);
    case WALK_ONE: return UINT64_C(1) << (i % 64);
    case WALK_ZERO: return ~(UINT64_C(1) << (i % 64));
    case ADDRESS: return mem_pattern_word(MEM_PAT_ADDR_OWN, address, 0);
    case HASH: return i * UINT64_C(0x9e3779b97f4a7c15);
    default: return 0;
    }
}

size_t verify_words(const volatile uint64_t *p, size_t count, enum pattern pattern,
                    struct mismatch *first)
{
    size_t errors = 0;
    for (size_t i = 0; i < count; ++i) {
        uint64_t expected = ram_word(pattern, i, (uintptr_t)&p[i]);
        uint64_t actual = p[i];
        if (actual == expected) continue;
        if (!errors && first) *first = (struct mismatch){i, expected, actual};
        ++errors;
    }
    return errors;
}

int test_ram(size_t mib)
{
    if (mib < 1 || mib > 32) return 2;
    size_t bytes = mib * 1024 * 1024;
    size_t count = bytes / sizeof(uint64_t);
    void *region = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED) {
        report("RAM N/A | allocation failed\n");
        return 2;
    }
    static const char *names[] = {"Zero","Ones","55","AA","Walking1","Walking0","Address","Hash"};
    _Static_assert(sizeof names / sizeof names[0] == PATTERNS, "pattern names mismatch");
    volatile uint64_t *p = region;
    size_t errors = 0;
    for (enum pattern pass = ZERO; pass < PATTERNS; ++pass) {
        for (size_t i = 0; i < count; ++i)
            p[i] = ram_word(pass, i, (uintptr_t)&p[i]);
        struct mismatch first;
        size_t n = verify_words(p, count, pass, &first);
        if (n) report("RAM %s word=%zu expected=%016" PRIx64 " actual=%016" PRIx64
                      " mask=%016" PRIx64 "\n", names[pass], first.index, first.expected,
                      first.actual, first.expected ^ first.actual);
        errors += n;
    }
    munmap(region, bytes);
    report("RAM %s | %zu MiB virtual, %d patterns, %zu mismatches\n",
           errors ? "FAIL" : "PASS", mib, PATTERNS, errors);
    return errors ? 1 : 0;
}
