#pragma once
#include <stddef.h>
#include <stdint.h>

enum pattern { ZERO, ONES, CHECK55, CHECKAA, WALK_ONE, WALK_ZERO, ADDRESS, HASH, PATTERNS };
struct mismatch { size_t index; uint64_t expected, actual; };
uint64_t ram_word(enum pattern pattern, size_t i, uintptr_t address);
size_t verify_words(const volatile uint64_t *p, size_t count, enum pattern pattern,
                    struct mismatch *first);
int test_ram(size_t mib);
