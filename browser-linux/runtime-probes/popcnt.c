#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Compile inside the guest, without enabling compiler-generated POPCNT:
 * cc -O2 -march=x86-64 -mno-popcnt /hot/popcnt.c -o /tmp/popcnt
 * The volatile inline assembly is the actual x86 instruction under test.
 * No builtin count is used as its oracle. */
static volatile uint64_t inputs[] = {
    UINT64_C(0), UINT64_C(1), UINT64_C(2),
    UINT64_C(0x80000000), UINT64_C(0x8000000000000000),
    UINT64_C(0x00000000ffffffff), UINT64_C(0xffffffff00000000),
    UINT64_C(0xffffffffffffffff), UINT64_C(0xaaaaaaaaaaaaaaaa),
    UINT64_C(0x5555555555555555), UINT64_C(0x0101010101010101),
    UINT64_C(0x0123456789abcdef), UINT64_C(0xffffffff81adc6c0),
    UINT64_C(0xffff90e181124c80), UINT64_C(0xdeadbeef00000001)
};

static unsigned reference(uint64_t value) {
    unsigned count = 0;
    for (unsigned bit = 0; bit < 64; ++bit) {
        count += (unsigned)(value & 1);
        value >>= 1;
    }
    return count;
}

__attribute__((noinline))
static int check(uint64_t input, unsigned expected32, unsigned expected64,
                 unsigned round, unsigned index) {
    uint64_t separate32 = UINT64_MAX, separate64;
    uint64_t aliased32 = input, aliased64 = input;
    /* A 32-bit destination must clear the upper half of the actual x86 GPR.
     * Keep the entire uint64_t output visible to C to observe that rule. */
    __asm__ volatile ("popcntl %k1, %k0" : "+&r"(separate32) : "r"(input) : "cc");
    __asm__ volatile ("popcntq %1, %0" : "=&r"(separate64) : "r"(input) : "cc");
    __asm__ volatile ("popcntl %k0, %k0" : "+r"(aliased32) : : "cc");
    __asm__ volatile ("popcntq %0, %0" : "+r"(aliased64) : : "cc");
    if (separate32 != expected32 || aliased32 != expected32 ||
        separate64 != expected64 || aliased64 != expected64) {
        fprintf(stderr, "POPCNT_FAIL round=%u case=%u input=%016" PRIx64
                " expected=%u/%u separate=%" PRIu64 "/%" PRIu64
                " aliased=%" PRIu64 "/%" PRIu64 "\n",
                round, index, input, expected32, expected64,
                separate32, separate64, aliased32, aliased64);
        return 1;
    }
    return 0;
}

int main(void) {
    enum { cases = sizeof(inputs) / sizeof(inputs[0]), rounds = 512 };
    unsigned expected32[cases], expected64[cases];
    for (unsigned i = 0; i < cases; ++i) {
        uint64_t value = inputs[i];
        expected32[i] = reference((uint32_t)value);
        expected64[i] = reference(value);
    }
    /* Each shared instruction path executes beyond the pinned 32-entry JIT
     * promotion threshold: cold TCI and then hot generated Wasm, not just one
     * instruction interpreted at startup. Inputs remain volatile every round. */
    for (unsigned round = 0; round < rounds; ++round) {
        for (unsigned i = 0; i < cases; ++i) {
            if (check(inputs[i], expected32[i], expected64[i], round, i))
                return EXIT_FAILURE;
        }
    }
    printf("STING_POPCNT_OK rounds=%u cases=%u instructions=%u widths=32,64 alias=both zero_extend=verified\n",
           rounds, cases, rounds * cases * 4);
    return EXIT_SUCCESS;
}
