#include "engine.h"
#include <stdlib.h>
#include <string.h>

enum { N = 64 };
struct sample { uint8_t alu[65536]; double fpu[N * N]; };
struct scratch { double a[N * N]; double b[N * N]; };

static uint64_t rotate(uint64_t x, unsigned n)
{
    return (x << n) | (x >> (64 - n));
}

/* Same operation order as cpu.rs. Compare the entire ALU buffer directly. */
static void compute(struct sample *out, struct scratch *tmp, uint64_t seed)
{
    uint64_t state = seed ^ UINT64_C(0x9e3779b97f4a7c15);
    for (size_t i = 0; i < sizeof out->alu; ++i) {
        state = rotate(state + i, 13) ^ UINT64_C(0xd6e8feb86659fd93);
        state *= UINT64_C(0xa0761d6478bd642f);
        out->alu[i] = (uint8_t)(state ^ (state >> 32));
    }
    for (unsigned r = 1; r <= 8; ++r) {
        for (size_t i = 0; i < sizeof out->alu; ++i) {
            state = rotate(state + (out->alu[i] ^ i), 17);
            state ^= state >> 23;
            unsigned v = (uint8_t)(out->alu[i] + state);
            out->alu[i] = (uint8_t)((v << r) | (v >> (8 - r)));
        }
    }
    for (int i = 0; i < N*N; ++i) {
        tmp->a[i] = (i % 127 - 63.0 + (seed % 1024)) * 0.001337;
        tmp->b[i] = (i % 113 - 56.0 - (seed % 1024)) * 0.007331;
        out->fpu[i] = 0.0;
    }
    for (int i = 0; i < N; ++i)
        for (int k = 0; k < N; ++k)
            for (int j = 0; j < N; ++j)
                out->fpu[i*N+j] += tmp->a[i*N+k] * tmp->b[k*N+j];
}

enum status cpu_check(void)
{
    struct sample *reference = malloc(sizeof *reference);
    struct sample *current = malloc(sizeof *current);
    struct scratch *tmp = malloc(sizeof *tmp);
    if (!reference || !current || !tmp) {
        free(reference);
        free(current);
        free(tmp);
        return UNAVAILABLE;
    }
    volatile uint64_t seed = 0;
    compute(reference, tmp, seed);
    enum status st = PASS;
    for (int i = 0; i < 4; ++i) {
        compute(current, tmp, seed);
        if (memcmp(reference->alu, current->alu, sizeof current->alu) ||
            memcmp(reference->fpu, current->fpu, sizeof current->fpu)) {
            st = FAIL;
            break;
        }
    }
    free(reference);
    free(current);
    free(tmp);
    return st;
}
