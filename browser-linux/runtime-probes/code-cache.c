#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if !defined(__x86_64__)
#error "This probe must be an actual x86_64 Linux ELF consumer"
#endif

/* Compile and run inside the guest, not as host Wasm:
 * cc -O2 -std=gnu11 -march=x86-64 /hot/code-cache.c -o /tmp/code-cache
 * /tmp/code-cache
 * Every successful executable call is checked against its numeric cookie.
 * There is no QEMU/cache introspection or concurrent instruction-byte writer.
 */
#define ARENA_ADDRESS UINT64_C(0x3004000000)
#define ADDRESS_SPACE_ROUNDS 4096
#define MUTATION_ROUNDS 64
#define HOT_CALLS 64
#define SPANNING_WARM_CALLS 4096
#define BLOCKS 512
#define BLOCK_STRIDE 64
#define BLOCK_SETS 3
#define BLOCK_PASSES 64
#define PARENT_COOKIE UINT32_C(0x13579bdf)
#define CHILD_COOKIE UINT32_C(0x2468ace1)

static uint64_t checks;
static void *fault_pc;

static void fail(const char *operation)
{
    perror(operation);
    exit(EXIT_FAILURE);
}

static void require(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "code-cache probe: %s\n", message);
        exit(EXIT_FAILURE);
    }
}

static void protect(void *address, size_t bytes, int permissions)
{
    if (mprotect(address, bytes, permissions) != 0)
        fail("mprotect code");
}

/* MAP_FIXED is restricted to our own reserved arena, never arbitrary memory. */
static void replace_rw(void *address, size_t bytes)
{
    void *result = mmap(address, bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (result == MAP_FAILED)
        fail("mmap replace code");
    require(result == address, "replacement mapping moved");
}

static void emit(unsigned char *address, uint32_t cookie)
{
    address[0] = 0xb8; /* mov eax, imm32; ret */
    memcpy(address + 1, &cookie, sizeof(cookie));
    address[5] = 0xc3;
}

/* Serialize the executing x86 CPU after writes, including writes via aliases.
 * __builtin___clear_cache alone is a no-op on x86 and is not our ordering rule.
 */
static void synchronize_code(void)
{
    uint32_t a = 0, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d)
                     : : "memory");
}

__attribute__((noinline)) static uint32_t execute(void *address)
{
    typedef uint32_t (*function)(void);
    __asm__ volatile("" : : : "memory");
    return ((function)(uintptr_t)address)();
}

static uint32_t check_one(void *address, uint32_t expected,
                          const char *phase, unsigned round)
{
    uint32_t actual = execute(address);
    if (actual != expected) {
        fprintf(stderr, "CODE_CACHE_FAIL phase=%s round=%u pc=%p "
                "expected=%08" PRIx32 " actual=%08" PRIx32 "\n",
                phase, round, address, expected, actual);
        exit(EXIT_FAILURE);
    }
    checks++;
    return actual;
}

static void check_hot(void *address, uint32_t expected,
                      const char *phase, unsigned round)
{
    for (unsigned call = 0; call < HOT_CALLS; call++)
        check_one(address, expected, phase, round);
}

static void write_exact(int fd, const void *buffer, size_t bytes)
{
    const unsigned char *p = buffer;
    while (bytes != 0) {
        ssize_t n = write(fd, p, bytes);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            fail("write code handshake");
        require(n != 0, "empty handshake write");
        p += n;
        bytes -= (size_t)n;
    }
}

static void read_exact(int fd, void *buffer, size_t bytes)
{
    unsigned char *p = buffer;
    while (bytes != 0) {
        ssize_t n = read(fd, p, bytes);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            fail("read code handshake");
        require(n != 0, "unexpected handshake EOF");
        p += n;
        bytes -= (size_t)n;
    }
}

static void wait_success(pid_t child, int expected, const char *message)
{
    int status;
    pid_t result;
    do {
        result = waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
    if (result != child)
        fail("waitpid code child");
    require(WIFEXITED(status) && WEXITSTATUS(status) == expected, message);
}

static void address_spaces(unsigned char *code, size_t page)
{
    int to_child[2], to_parent[2];
    replace_rw(code, page);
    emit(code, PARENT_COOKIE);
    protect(code, page, PROT_READ | PROT_EXEC);
    synchronize_code();
    check_hot(code, PARENT_COOKIE, "before-fork", 0);
    if (pipe(to_child) != 0 || pipe(to_parent) != 0)
        fail("pipe code handshake");
    pid_t child = fork();
    if (child < 0)
        fail("fork executable COW");
    if (child == 0) {
        close(to_child[1]);
        close(to_parent[0]);
        /* The virtual PC stays identical; this write creates private COW code. */
        protect(code, page, PROT_READ | PROT_WRITE);
        emit(code, CHILD_COOKIE);
        protect(code, page, PROT_READ | PROT_EXEC);
        synchronize_code();
        for (unsigned round = 0; round < ADDRESS_SPACE_ROUNDS; round++) {
            uint32_t token[2];
            read_exact(to_child[0], token, sizeof(token));
            require(token[0] == round && token[1] == PARENT_COOKIE,
                    "parent code handshake value or sequence changed");
            token[1] = check_one(code, CHILD_COOKIE, "child-cow", round);
            write_exact(to_parent[1], token, sizeof(token));
        }
        close(to_child[0]);
        close(to_parent[1]);
        _exit(EXIT_SUCCESS);
    }
    close(to_child[0]);
    close(to_parent[1]);
    for (unsigned round = 0; round < ADDRESS_SPACE_ROUNDS; round++) {
        uint32_t token[2] = {
            round, check_one(code, PARENT_COOKIE, "parent-address-space", round)
        };
        write_exact(to_child[1], token, sizeof(token));
        read_exact(to_parent[0], token, sizeof(token));
        require(token[0] == round && token[1] == CHILD_COOKIE,
                "child code handshake value or sequence changed");
    }
    close(to_child[1]);
    close(to_parent[0]);
    wait_success(child, EXIT_SUCCESS, "executable COW child failed");
    check_hot(code, PARENT_COOKIE, "after-fork", 0);
}

static uint32_t permission_mutation(unsigned char *code, size_t page)
{
    uint32_t cookie = 0;
    replace_rw(code, page);
    for (unsigned round = 0; round < MUTATION_ROUNDS; round++) {
        protect(code, page, PROT_READ | PROT_WRITE);
        cookie = UINT32_C(0x41000000) | (round * UINT32_C(0x010101));
        emit(code, cookie);
        protect(code, page, PROT_READ | PROT_EXEC);
        synchronize_code();
        check_hot(code, cookie, "rw-rx-mutation", round);
    }
    return cookie;
}

static void alias_mutation(unsigned char *rx, size_t page)
{
    char name[] = "/tmp/sting-code-cache-XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0)
        fail("mkstemp code backing");
    if (unlink(name) != 0)
        fail("unlink code backing");
    if (ftruncate(fd, (off_t)page) != 0)
        fail("ftruncate code backing");
    unsigned char *rw = mmap(NULL, page, PROT_READ | PROT_WRITE,
                             MAP_SHARED, fd, 0);
    if (rw == MAP_FAILED)
        fail("mmap writable code alias");
    void *mapped = mmap(rx, page, PROT_READ | PROT_EXEC,
                        MAP_SHARED | MAP_FIXED, fd, 0);
    if (mapped == MAP_FAILED)
        fail("mmap executable code alias");
    require(mapped == rx && rw != rx, "code aliases are not distinct mappings");
    if (close(fd) != 0)
        fail("close code backing");
    /* RX permissions never change here; invalidation must follow backing writes. */
    for (unsigned round = 0; round < MUTATION_ROUNDS; round++) {
        uint32_t cookie = UINT32_C(0x52000000) | (round * UINT32_C(0x010101));
        emit(rw, cookie);
        synchronize_code();
        check_hot(rx, cookie, "shared-rw-rx-alias", round);
    }
    if (munmap(rw, page) != 0)
        fail("munmap writable code alias");
}

static void execute_fault(int signal, siginfo_t *info, void *context)
{
    (void)context;
    _exit(signal == SIGSEGV && info->si_code == SEGV_ACCERR &&
          info->si_addr == fault_pc ? 77 : 78);
}

static void remove_execute(unsigned char *code, size_t page, uint32_t cookie)
{
    check_one(code, cookie, "before-noexec", 0);
    pid_t child = fork();
    if (child < 0)
        fail("fork noexec child");
    if (child == 0) {
        check_one(code, cookie, "child-before-noexec", 0);
        struct sigaction action = {0};
        action.sa_sigaction = execute_fault;
        action.sa_flags = SA_SIGINFO;
        if (sigemptyset(&action.sa_mask) != 0 ||
            sigaction(SIGSEGV, &action, NULL) != 0)
            fail("sigaction noexec child");
        fault_pc = code;
        protect(code, page, PROT_READ);
        execute(code);
        _exit(79); /* Returning through a stale executable translation must fail. */
    }
    wait_success(child, 77, "execute removal did not fault at the expected PC");
}

static void remap_code(unsigned char *code, size_t page)
{
    for (unsigned round = 0; round < MUTATION_ROUNDS; round++) {
        replace_rw(code, page);
        uint32_t cookie = UINT32_C(0x60000000) | (round * UINT32_C(0x010101));
        emit(code, cookie);
        protect(code, page, PROT_READ | PROT_EXEC);
        synchronize_code();
        check_hot(code, cookie, "same-va-unmap-remap", round);
        if (munmap(code, page) != 0)
            fail("munmap executable page");
    }
}

static void spanning_code(unsigned char *pages, size_t page)
{
    unsigned char *code = pages + page - 2;
    unsigned char *second = pages + page;
    replace_rw(pages, 2 * page);
    emit(code, UINT32_C(0x6300005a));
    protect(pages, 2 * page, PROT_READ | PROT_EXEC);
    synchronize_code();
    for (unsigned warm = 0; warm < SPANNING_WARM_CALLS; warm++)
        check_one(code, UINT32_C(0x6300005a), "spanning-initial", warm);
    for (unsigned round = 0; round < MUTATION_ROUNDS; round++) {
        /* Never change the first page or its mov opcode/low immediate byte. */
        if (round & 1)
            replace_rw(second, page);
        else
            protect(second, page, PROT_READ | PROT_WRITE);
        uint32_t cookie = UINT32_C(0x6300005a) | ((round + 1) << 8);
        uint32_t high = cookie >> 8;
        memcpy(second, &high, 3);
        second[3] = 0xc3;
        protect(second, page, PROT_READ | PROT_EXEC);
        synchronize_code();
        check_hot(code, cookie, "spanning-second-page-only", round);
    }
}

static void many_blocks(unsigned char *code, size_t bytes)
{
    for (unsigned set = 0; set < BLOCK_SETS; set++) {
        if (set == 1)
            protect(code, bytes, PROT_READ | PROT_WRITE);
        else
            replace_rw(code, bytes);
        for (unsigned block = 0; block < BLOCKS; block++) {
            uint32_t cookie = UINT32_C(0x70000000) | (set << 16) | block;
            emit(code + block * BLOCK_STRIDE, cookie);
        }
        protect(code, bytes, PROT_READ | PROT_EXEC);
        synchronize_code();
        /* No syscalls in the call sweep. Independent functions, including
         * repeated page offsets, exercise bounded-log and refill workloads.
         * Exact internal saturation/full-flush coverage needs owner counters;
         * this black-box consumer does not claim it can observe those events.
         */
        for (unsigned pass = 0; pass < BLOCK_PASSES; pass++) {
            for (unsigned block = 0; block < BLOCKS; block++) {
                uint32_t cookie = UINT32_C(0x70000000) | (set << 16) | block;
                check_one(code + block * BLOCK_STRIDE, cookie,
                          "multi-page-block-sweep", set * BLOCK_PASSES + pass);
            }
        }
    }
}

int main(void)
{
    require(sizeof(uintptr_t) == 8, "requires a 64-bit guest address space");
    long size = sysconf(_SC_PAGESIZE);
    require(size >= 4096 && size <= 65536, "unsupported guest page size");
    size_t page = (size_t)size;
    size_t block_bytes = (BLOCKS * BLOCK_STRIDE + page - 1) / page * page;
    size_t arena_bytes = 6 * page + block_bytes;
    unsigned char *arena = mmap((void *)(uintptr_t)ARENA_ADDRESS, arena_bytes,
                                PROT_NONE,
                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                                -1, 0);
    if (arena == MAP_FAILED)
        fail("mmap isolated code arena");
    require((uintptr_t)arena == ARENA_ADDRESS, "fixed code arena moved");

    address_spaces(arena, page);
    uint32_t last_cookie = permission_mutation(arena + page, page);
    alias_mutation(arena + 2 * page, page);
    remove_execute(arena + page, page, last_cookie);
    remap_code(arena + 3 * page, page);
    spanning_code(arena + 4 * page, page);
    many_blocks(arena + 6 * page, block_bytes);

    if (munmap(arena, arena_bytes) != 0)
        fail("munmap code arena");
    printf("STING_CODE_CACHE_OK parent_checks=%" PRIu64
           " child_checks=%u address_space_rounds=%u mutation_rounds=%u "
           "blocks=%u block_sets=%u block_passes=%u parent_cookie=%08" PRIx32
           " child_cookie=%08" PRIx32 " noexec_exit=77 arena_bytes=%zu\n",
           checks, ADDRESS_SPACE_ROUNDS, ADDRESS_SPACE_ROUNDS, MUTATION_ROUNDS,
           BLOCKS, BLOCK_SETS, BLOCK_PASSES, PARENT_COOKIE, CHILD_COOKIE, arena_bytes);
    return EXIT_SUCCESS;
}
