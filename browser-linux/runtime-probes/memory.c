#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* Same low 32 bits, distinct full guest virtual tags. */
#define ADDRESS_A UINT64_C(0x1004000000)
#define ADDRESS_B UINT64_C(0x2004000000)
#define ROUNDS 4096

static void fail(const char *operation)
{
    perror(operation);
    exit(1);
}

__attribute__((noinline)) static void store64(void *address, uint64_t value)
{
    memcpy(address, &value, sizeof(value));
}

__attribute__((noinline)) static uint64_t load64(const void *address)
{
    uint64_t value;
    memcpy(&value, address, sizeof(value));
    return value;
}

static void require(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "memory probe: %s\n", message);
        exit(1);
    }
}

static unsigned char *mapping(uintptr_t address, size_t bytes)
{
    void *result = mmap((void *)address, bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (result == MAP_FAILED)
        fail("mmap distinct high guest address");
    require((uintptr_t)result == address, "fixed mapping moved");
    return result;
}

int main(void)
{
    require(sizeof(uintptr_t) == 8, "requires an actual 64-bit Linux guest");
    long page_size = sysconf(_SC_PAGESIZE);
    require(page_size >= 4096, "invalid guest page size");
    size_t page = (size_t)page_size, bytes = 4 * page;
    unsigned char *a = mapping(ADDRESS_A, bytes);
    unsigned char *b = mapping(ADDRESS_B, bytes);
    uint64_t state = UINT64_C(0x99bd3481a24c773e);
    uint64_t expected_a = 0, expected_b = 0;
    for (unsigned round = 0; round < ROUNDS; round++) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        size_t offset = ((round % 3) + 1) * page - 3;
        store64(a + offset, state);
        store64(b + offset, ~state);
        __asm__ volatile("" ::: "memory");
        require(load64(a + offset) == state, "high-address A or cross-page load aliased");
        require(load64(b + offset) == ~state, "high-address B or cross-page load aliased");
        if (round == ROUNDS - 1) {
            expected_a = state;
            expected_b = ~state;
        }
    }
    size_t final_offset = (((ROUNDS - 1) % 3) + 1) * page - 3;
    size_t protected_page = (final_offset / page + 1) * page;
    if (mprotect(b + protected_page, page, PROT_READ) != 0)
        fail("mprotect read-only");
    require(load64(b + final_offset) == expected_b, "read-only cross-page read changed");
    if (mprotect(b + protected_page, page, PROT_READ | PROT_WRITE) != 0)
        fail("mprotect writable");
    store64(b + final_offset, expected_b ^ UINT64_C(0x1020304050607080));
    expected_b ^= UINT64_C(0x1020304050607080);
    __asm__ volatile("" ::: "memory");
    require(load64(b + final_offset) == expected_b, "permission transition retained a stale entry");

    pid_t child = fork();
    if (child < 0)
        fail("fork");
    if (child == 0) {
        store64(a + final_offset, 17);
        store64(b + final_offset, 29);
        __asm__ volatile("" ::: "memory");
        _exit(load64(a + final_offset) == 17 && load64(b + final_offset) == 29 ? 0 : 1);
    }
    int status;
    if (waitpid(child, &status, 0) != child)
        fail("waitpid");
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "child COW memory read/write failed");
    require(load64(a + final_offset) == expected_a && load64(b + final_offset) == expected_b,
            "child COW writes escaped into parent mappings");

    if (munmap(a, bytes) != 0)
        fail("munmap");
    a = mapping(ADDRESS_A, bytes);
    for (size_t offset = 0; offset < bytes; offset++)
        require(((volatile unsigned char *)a)[offset] == 0, "remap reused stale host memory");
    require(load64(b + final_offset) == expected_b, "remap invalidated the wrong high-address mapping");
    if (munmap(a, bytes) != 0 || munmap(b, bytes) != 0)
        fail("final munmap");
    printf("STING_MEMORY_PROBE_OK rounds=%u page=%zu high_tag_collision=verified cross_page=verified permissions=verified cow=verified remap=verified\n", ROUNDS, page);
    return 0;
}
