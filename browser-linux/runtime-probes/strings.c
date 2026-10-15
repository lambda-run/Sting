#define _GNU_SOURCE
#include <asm/prctl.h>
#include <errno.h>
#include <inttypes.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

/* Compile as a real x86-64 Linux ELF, e.g. cc -O2 -Wall -Wextra strings.c -o strings. */
#define ADDRESS_A UINT64_C(0x1004000000)
#define ADDRESS_B UINT64_C(0x2004000000)
#define FLAG_MASK UINT64_C(0xcd5) /* Arithmetic flags and DF, not reserved bits. */

struct registers {
    uint64_t src, dst, count, value, requested_flags, flags, instruction, input_flags, end;
};
_Static_assert(offsetof(struct registers, end) == 64, "assembly register layout");
typedef void (*string_op)(struct registers *);

/* No compiler/libc replacement: each consumer executes an actual REP opcode.
 * DF is set only immediately around REP and cleared before returning to C.
 * Labels let the signal checks distinguish REP restart from its successor.
 */
#define STRING_ASM(name, instruction) \
    static __attribute__((naked, noinline)) \
    void name(struct registers *unused __attribute__((unused))) \
    { \
        __asm__ volatile("movq %rdi,%r8\n\t" \
            "movq 0(%r8),%rsi\n\t" \
            "movq 8(%r8),%rdi\n\t" \
            "movq 16(%r8),%rcx\n\t" \
            "movq 24(%r8),%rax\n\t" \
            "leaq 1f(%rip),%r9\n\t" \
            "movq %r9,48(%r8)\n\t" \
            "leaq 2f(%rip),%r9\n\t" \
            "movq %r9,64(%r8)\n\t" \
            "movq 56(%r8),%r9\n\t" \
            "movq %r9,32(%r8)\n\t" \
            "pushq %r9\n\tpopfq\n" \
            "1:\n\t" instruction "\n" \
            "2:\n\tpushfq\n\tpopq %r9\n\tcld\n\t" \
            "movq %rsi,0(%r8)\n\t" \
            "movq %rdi,8(%r8)\n\t" \
            "movq %rcx,16(%r8)\n\t" \
            "movq %rax,24(%r8)\n\t" \
            "movq %r9,40(%r8)\n\tret\n"); \
    }
STRING_ASM(probe_movsb, "rep movsb");
STRING_ASM(probe_movsw, "rep movsw");
STRING_ASM(probe_movsl, "rep movsl");
STRING_ASM(probe_movsq, "rep movsq");
STRING_ASM(probe_stosb, "rep stosb");
STRING_ASM(probe_stosw, "rep stosw");
STRING_ASM(probe_stosl, "rep stosl");
STRING_ASM(probe_stosq, "rep stosq");
STRING_ASM(probe_addr32_movsb, "addr32 rep movsb");
STRING_ASM(probe_gs_movsb, "gs rep movsb");

static string_op movs[] = {probe_movsb, probe_movsw, probe_movsl, probe_movsq};
static string_op stos[] = {probe_stosb, probe_stosw, probe_stosl, probe_stosq};
static size_t page, bytes;
static unsigned cases;
static sigjmp_buf fault_return;
static volatile sig_atomic_t fault_active, fault_seen, trap_active, trap_seen, trap_bad;
static volatile struct registers fault_regs, trap_start;
static volatile uintptr_t fault_address;
static volatile sig_atomic_t trap_width, trap_fill;

static void fail(const char *operation)
{
    perror(operation);
    exit(1);
}

static void require(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "strings probe: %s (case %u)\n", message, cases);
        exit(1);
    }
}

/* Kernel signal entry normally clears DF too; explicitly do so before any C. */
extern void string_signal_entry(int, siginfo_t *, void *);
void string_signal_c(int signal_number, siginfo_t *info, void *context);
__asm__(".text\n.globl string_signal_entry\n.type string_signal_entry,@function\n"
        "string_signal_entry:\n\tcld\n\tjmp string_signal_c\n"
        ".size string_signal_entry,.-string_signal_entry\n");

void string_signal_c(int signal_number, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;
    greg_t *g = uc->uc_mcontext.gregs;
    if (signal_number == SIGTRAP && trap_active) {
        uint64_t left = trap_start.count > (uint64_t)trap_seen + 1
                      ? trap_start.count - (uint64_t)trap_seen - 1 : 0;
        uint64_t done = trap_start.count - left;
        uint64_t delta = done * trap_width;
        if (trap_start.input_flags & 0x400)
            delta = -delta;
        trap_seen++;
        if ((uint64_t)g[REG_RCX] != left ||
            (uint64_t)g[REG_RSI] != trap_start.src + (trap_fill ? 0 : delta) ||
            (uint64_t)g[REG_RDI] != trap_start.dst + delta ||
            (uint64_t)g[REG_RAX] != trap_start.value ||
            ((uint64_t)g[REG_EFL] & FLAG_MASK) != (trap_start.input_flags & FLAG_MASK) ||
            (uint64_t)g[REG_RIP] != (left ? trap_start.instruction : trap_start.end))
            trap_bad = 1;
        if (!left || trap_bad)
            g[REG_EFL] &= ~0x100; /* Stop TF before any non-REP instruction. */
        return;
    }
    if (signal_number == SIGSEGV && fault_active) {
        fault_regs.src = g[REG_RSI];
        fault_regs.dst = g[REG_RDI];
        fault_regs.count = g[REG_RCX];
        fault_regs.value = g[REG_RAX];
        fault_regs.flags = g[REG_EFL];
        fault_regs.instruction = g[REG_RIP];
        fault_address = (uintptr_t)info->si_addr;
        fault_seen = 1;
        siglongjmp(fault_return, 1);
    }
    _exit(120 + signal_number);
}

static unsigned char *mapping(uintptr_t address, size_t length)
{
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    if (address)
        flags |= MAP_FIXED_NOREPLACE;
    void *p = mmap((void *)address, length, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED)
        fail("mmap");
    require(!address || (uintptr_t)p == address, "fixed mapping moved");
    return p;
}

static void protect(void *p, size_t length, int protection)
{
    if (mprotect(p, length, protection))
        fail("mprotect");
}

static void unmap(void *p, size_t length)
{
    if (munmap(p, length))
        fail("munmap");
}

static void seed(unsigned char *p, size_t length, unsigned salt)
{
    for (size_t i = 0; i < length; ++i)
        p[i] = (unsigned char)((i * 37 + salt * 19) ^ (i >> 8));
}

/* Deliberately sequential: load the COMPLETE element, then store it.  This is
 * not memmove, including destructive overlap and aliases of the same page.
 */
static void reference(unsigned char *dst, const unsigned char *src, size_t n,
                      unsigned width, int backwards, int fill, uint64_t value)
{
    volatile unsigned char *d = dst;
    const volatile unsigned char *s = src;
    while (n--) {
        uint64_t element = value;
        if (!fill) {
            element = 0;
            for (unsigned b = 0; b < width; ++b)
                element |= (uint64_t)s[b] << (8 * b);
        }
        for (unsigned b = 0; b < width; ++b)
            d[b] = element >> (8 * b);
        if (n) {
            if (!fill)
                s += backwards ? -(ptrdiff_t)width : (ptrdiff_t)width;
            d += backwards ? -(ptrdiff_t)width : (ptrdiff_t)width;
        }
    }
}

static struct registers initial(uintptr_t src, uintptr_t dst, size_t n,
                                 uint64_t value, int backwards)
{
    struct registers r = {.src = src, .dst = dst, .count = n, .value = value,
                          .input_flags = 0xad7 | (backwards ? 0x400 : 0)};
    return r;
}

static void completed(const struct registers *r, const struct registers *before,
                      unsigned width, int backwards, int fill)
{
    uint64_t delta = before->count * width;
    if (backwards)
        delta = -delta;
    require(r->count == 0, "completed count");
    require(r->src == before->src + (fill ? 0 : delta), "completed RSI");
    require(r->dst == before->dst + delta, "completed RDI");
    require(r->value == before->value, "accumulator changed");
    require((r->flags & FLAG_MASK) == (r->input_flags & FLAG_MASK), "flags changed");
}

static void fault(string_op op, struct registers *r)
{
    fault_seen = 0;
    fault_active = 1;
    if (!sigsetjmp(fault_return, 1))
        op(r);
    fault_active = 0;
    require(fault_seen, "expected SIGSEGV missing");
    require(fault_regs.instruction == r->instruction, "fault RIP is not REP");
    require(fault_regs.value == r->value, "fault accumulator changed");
    /* RF is added by the fault machinery; only arithmetic flags/DF are checked. */
    require((fault_regs.flags & FLAG_MASK) == (r->input_flags & FLAG_MASK),
            "fault flags changed");
}

static void matrix(unsigned char *a, unsigned char *b)
{
    unsigned char *ra = malloc(bytes), *rb = malloc(bytes);
    require(ra && rb, "reference allocation");
    for (unsigned log = 0; log < 4; ++log) {
        unsigned width = 1u << log;
        size_t counts[] = {0, 1, 2, page / width - 1, page / width,
                           page / width + 1, 2 * page / width + 3};
        for (int backwards = 0; backwards < 2; ++backwards)
            for (unsigned c = 0; c < sizeof(counts) / sizeof(counts[0]); ++c)
                for (unsigned layout = 0; layout < 3; ++layout)
                    for (int kind = 0; kind < 3; ++kind) {
                        size_t n = counts[c];
                        size_t so = 2 * page + (layout == 1 ? page - width : layout);
                        size_t d = 2 * page + (layout == 2 ? page - width : layout);
                        if (backwards && n) {
                            so += (n - 1) * width;
                            d += (n - 1) * width;
                        }
                        uint64_t value = kind == 1 ? 0 : UINT64_C(0x9182736455463728);
                        seed(a, bytes, 7);
                        seed(b, bytes, 23);
                        memcpy(ra, a, bytes);
                        memcpy(rb, b, bytes);
                        reference(rb + d, ra + so, n, width, backwards, kind != 0, value);
                        struct registers r = initial((uintptr_t)a + so, (uintptr_t)b + d,
                                                       n, value, backwards), before = r;
                        (kind ? stos[log] : movs[log])(&r);
                        cases++;
                        completed(&r, &before, width, backwards, kind != 0);
                        require(!memcmp(a, ra, bytes) && !memcmp(b, rb, bytes),
                                "matrix bytes/canaries/high-address tags");
                    }
        for (int backwards = 0; backwards < 2; ++backwards) {
            /* Invalid addresses and nonzero upper count bits are intentional
             * for the zero-address-size case tested separately below. */
            struct registers r = initial(UINT64_C(0x700000000001),
                                           UINT64_C(0x700100000001), 0, ~UINT64_C(0), backwards);
            struct registers before = r;
            movs[log](&r);
            completed(&r, &before, width, backwards, 0);
            stos[log](&r);
            completed(&r, &before, width, backwards, 1);
            cases += 2;
        }
    }
    free(ra);
    free(rb);
}

static void overlap(unsigned char *a, unsigned char *alias)
{
    unsigned char *ref = malloc(bytes);
    require(ref != NULL, "overlap reference allocation");
    for (unsigned log = 0; log < 4; ++log) {
        unsigned width = 1u << log;
        ptrdiff_t offsets[] = {0, 1, -1, width, -(ptrdiff_t)width,
                               (ptrdiff_t)page - width, -(ptrdiff_t)(page - width)};
        for (int backwards = 0; backwards < 2; ++backwards)
            for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
                size_t n = page / width + 3;
                size_t so = 3 * page + 16;
                size_t d = so + offsets[i];
                if (backwards) {
                    so += (n - 1) * width;
                    d += (n - 1) * width;
                }
                seed(a, bytes, 41);
                memcpy(ref, a, bytes);
                reference(ref + d, ref + so, n, width, backwards, 0, 0);
                struct registers r = initial((uintptr_t)a + so, (uintptr_t)alias + d,
                                               n, 0x12345678, backwards), before = r;
                movs[log](&r);
                cases++;
                completed(&r, &before, width, backwards, 0);
                require(!memcmp(a, ref, bytes) && !memcmp(alias, ref, bytes),
                        "overlap/shared alias sequential-element semantics");
            }
    }
    free(ref);
}

static void aliases(void)
{
    int fd = memfd_create("strings-alias", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, bytes))
        fail("alias file");
    unsigned char *a = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    unsigned char *b = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (a == MAP_FAILED || b == MAP_FAILED)
        fail("alias mmap");
    overlap(a, b);
    unmap(a, bytes);
    unmap(b, bytes);
    close(fd);
}

static void faults(void)
{
    size_t length = 3 * page;
    unsigned char *s = mapping(0, length), *d = mapping(0, length);
    unsigned char *rs = malloc(length), *rd = malloc(length);
    require(rs && rd, "fault reference allocation");
    for (unsigned log = 0; log < 4; ++log) {
        unsigned width = 1u << log;
        for (int backwards = 0; backwards < 2; ++backwards)
            for (int destination_fault = 0; destination_fault < 2; ++destination_fault) {
                size_t bad = backwards ? 0 : page;
                size_t start = backwards ? page + 2 * width : page - 3 * width;
                seed(s, length, 11);
                seed(d, length, 37);
                memcpy(rs, s, length);
                memcpy(rd, d, length);
                reference(rd + start, rs + start, 3, width, backwards, 0, 0);
                protect((destination_fault ? d : s) + bad, page, PROT_NONE);
                struct registers r = initial((uintptr_t)s + start, (uintptr_t)d + start,
                                               6, 0x456789ab, backwards);
                fault(movs[log], &r);
                uint64_t delta = backwards ? -(uint64_t)(3 * width) : 3 * width;
                cases++;
                require(fault_regs.count == 3 && fault_regs.src == r.src + delta &&
                        fault_regs.dst == r.dst + delta, "fault completed-prefix registers");
                require(fault_address == (destination_fault ? r.dst : r.src) + delta,
                        "fault address after completed prefix");
                protect((destination_fault ? d : s) + bad, page, PROT_READ | PROT_WRITE);
                require(!memcmp(d, rd, length), "fault completed-prefix bytes/canaries");
            }
        for (int backwards = 0; backwards < 2; ++backwards) {
            size_t bad = backwards ? 0 : page;
            size_t start = backwards ? page + 2 * width : page - 3 * width;
            seed(d, length, 29);
            memcpy(rd, d, length);
            reference(rd + start, NULL, 3, width, backwards, 1, 0);
            protect(d + bad, page, PROT_NONE);
            struct registers fill = initial(0x12345678, (uintptr_t)d + start, 6, 0, backwards);
            fault(stos[log], &fill);
            uint64_t delta = backwards ? -(uint64_t)(3 * width) : 3 * width;
            cases++;
            require(fault_regs.count == 3 && fault_regs.src == fill.src &&
                    fault_regs.dst == fill.dst + delta &&
                    fault_address == fill.dst + delta, "STOS fault completed-prefix registers");
            protect(d + bad, page, PROT_READ | PROT_WRITE);
            require(!memcmp(d, rd, length), "STOS fault completed-prefix bytes/canaries");
        }
        /* If both operands fail, source must win without a destination write. */
        protect(s, page, PROT_NONE);
        protect(d, page, PROT_NONE);
        struct registers r = initial((uintptr_t)s, (uintptr_t)d, 3, 0, 0);
        fault(movs[log], &r);
        cases++;
        require(fault_address == (uintptr_t)s && fault_regs.count == 3 &&
                fault_regs.src == r.src && fault_regs.dst == r.dst, "source-first fault priority");
        protect(s, page, PROT_READ | PROT_WRITE);
        protect(d, page, PROT_READ | PROT_WRITE);
        if (width > 1) {
            /* An unaligned wide source element crosses into an inaccessible
             * page. No complete source load means no destination element. */
            for (int backwards = 0; backwards < 2; ++backwards) {
                seed(d, length, 9);
                memcpy(rd, d, length);
                protect(s + page, page, PROT_NONE);
                r = initial((uintptr_t)s + page - width + 1, (uintptr_t)d + page + 1,
                            2, 0, backwards);
                fault(movs[log], &r);
                cases++;
                require(fault_address == (uintptr_t)s + page && fault_regs.count == 2 &&
                        fault_regs.src == r.src && fault_regs.dst == r.dst,
                        "straddling element fault state");
                require(!memcmp(d, rd, length), "straddling source partially stored");
                protect(s + page, page, PROT_READ | PROT_WRITE);
            }
        }
    }
    free(rs);
    free(rd);
    unmap(s, length);
    unmap(d, length);
}

static void permissions_cow_remap(unsigned char **a_ptr, unsigned char *b)
{
    unsigned char *a = *a_ptr;
    seed(a, bytes, 5);
    seed(b, bytes, 13);
    protect(a, page, PROT_READ);
    struct registers r = initial((uintptr_t)b, (uintptr_t)a, page / 8, 0, 0);
    fault(probe_movsq, &r);
    require(fault_address == (uintptr_t)a && fault_regs.count == page / 8 &&
            fault_regs.src == r.src && fault_regs.dst == r.dst, "read-only MOVS progressed");
    r = initial((uintptr_t)b, (uintptr_t)a, page / 8, 0, 0);
    fault(probe_stosq, &r);
    require(fault_address == (uintptr_t)a && fault_regs.count == page / 8 &&
            fault_regs.src == r.src && fault_regs.dst == r.dst, "read-only STOS progressed");
    protect(a, page, PROT_READ | PROT_WRITE);
    probe_movsq(&r);
    require(!memcmp(a, b, page), "mprotect re-enable");
    unsigned char *snapshot = malloc(bytes);
    require(snapshot != NULL, "COW reference allocation");
    memcpy(snapshot, a, bytes);
    pid_t child = fork();
    if (child < 0)
        fail("fork");
    if (!child) {
        struct registers copy = initial((uintptr_t)b, (uintptr_t)a, page / 8, 0, 0);
        probe_stosq(&copy);
        for (size_t i = 0; i < page; ++i)
            if (((volatile unsigned char *)a)[i] != 0)
                _exit(2);
        copy = initial((uintptr_t)b + page, (uintptr_t)a + page, page / 8, 0, 0);
        probe_movsq(&copy);
        _exit(memcmp(a + page, b + page, page) ? 3 : 0);
    }
    int status;
    if (waitpid(child, &status, 0) != child)
        fail("waitpid");
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "COW child REP");
    require(!memcmp(a, snapshot, bytes), "COW child changed parent");
    free(snapshot);
    unmap(a, bytes);
    a = mapping(ADDRESS_A, bytes);
    for (size_t i = 0; i < bytes; ++i)
        require(((volatile unsigned char *)a)[i] == 0, "remap retained stale bytes");
    r = initial((uintptr_t)b, (uintptr_t)a, bytes / 8, 0, 0);
    probe_movsq(&r);
    require(!memcmp(a, b, bytes), "remap REP used stale host pointer");
    *a_ptr = a;
    cases += 6;
}

static void fallbacks(unsigned char *a, unsigned char *b)
{
    unsigned char *low = mapping(UINT64_C(0x30000000), 2 * page);
    seed(low, 2 * page, 3);
    struct registers r = initial(UINT64_C(0x7730000000), UINT64_C(0x8830000000) + page,
                                   UINT64_C(0x9900000003), 0x11223344, 0);
    probe_addr32_movsb(&r);
    require(r.src == UINT64_C(0x30000003) && r.dst == UINT64_C(0x30000003) + page &&
            !r.count && !memcmp(low, low + page, 3), "address-size-32 register zero extension");
    r = initial(UINT64_C(0x777000000001), UINT64_C(0x887000000001),
                UINT64_C(0x9900000000), 0, 0);
    struct registers before = r;
    probe_addr32_movsb(&r);
    require(r.src == before.src && r.dst == before.dst && r.count == before.count,
            "address-size-32 zero count touched registers");
    unsigned char *wrap = mapping(UINT64_C(0xfffff000), page);
    seed(wrap, page, 1);
    r = initial((uintptr_t)low | UINT64_C(0x7700000000), UINT64_C(0x88fffffff8), 12, 0, 0);
    fault(probe_addr32_movsb, &r);
    require(fault_address == 0 && fault_regs.count == 4 && fault_regs.dst == 0 &&
            fault_regs.src == (uintptr_t)low + 8 && !memcmp(wrap + page - 8, low, 8),
            "address-size-32 wrap/fault progress");
    unmap(wrap, page);
    unmap(low, 2 * page);

    unsigned long original_gs;
    if (syscall(SYS_arch_prctl, ARCH_GET_GS, &original_gs) ||
        syscall(SYS_arch_prctl, ARCH_SET_GS, (uintptr_t)a))
        fail("GS base");
    seed(a, bytes, 43);
    r = initial(128, (uintptr_t)b, page + 3, 0, 0);
    probe_gs_movsb(&r);
    if (syscall(SYS_arch_prctl, ARCH_SET_GS, original_gs))
        fail("restore GS base");
    require(!memcmp(a + 128, b, page + 3) && r.src == 128 + page + 3 && !r.count,
            "GS segment override fallback");
    cases += 4;
}

static void debug_steps(unsigned char *a, unsigned char *b)
{
    for (unsigned log = 0; log < 4; ++log)
        for (int backwards = 0; backwards < 2; ++backwards)
            for (unsigned kind = 0; kind < 2; ++kind)
                for (unsigned test = 0; test < 3; ++test) {
                    size_t n = test == 2 ? 3 : test;
                    string_op op = kind ? stos[log] : movs[log];
                    struct registers r = initial((uintptr_t)a + page, (uintptr_t)b + page,
                                                   n, 0, backwards);
                    /* Discover labels without touching data, then set TF
                     * immediately before the actual REP instruction. */
                    struct registers labels = r;
                    labels.count = 0;
                    op(&labels);
                    r.instruction = labels.instruction;
                    r.end = labels.end;
                    r.input_flags |= 0x100;
                    trap_start = r;
                    trap_width = 1u << log;
                    trap_fill = kind;
                    trap_seen = trap_bad = 0;
                    trap_active = 1;
                    op(&r);
                    trap_active = 0;
                    cases++;
                    require(!trap_bad && (size_t)trap_seen == (n ? n : 1),
                            "TF per-element traps/restart state");
                    struct registers before = trap_start;
                    completed(&r, &before, 1u << log, backwards, kind);
                }
}

static void self_modifying_code(void)
{
    int fd = memfd_create("strings-code", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, page))
        fail("code file");
    unsigned char *code = mmap(NULL, page, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_SHARED, fd, 0);
    unsigned char *alias = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (code == MAP_FAILED || alias == MAP_FAILED)
        fail("code mmap");
    const unsigned char function[] = {0xb8, 1, 0, 0, 0, 0xc3}; /* mov $1,%eax; ret */
    memcpy(code, function, sizeof(function));
    int (*volatile execute)(void) = (int (*)(void))code;
    require(execute() == 1, "initial executable bytes");
    uint32_t value = 0x12345678;
    struct registers r = initial((uintptr_t)&value, (uintptr_t)code + 1, 4, 0, 0);
    probe_movsb(&r);
    require(execute() == (int)value, "direct REP code mutation not invalidated");
    value = 0x23456719;
    r = initial((uintptr_t)&value, (uintptr_t)alias + 1, 4, 0, 0);
    probe_movsb(&r);
    require(execute() == (int)value, "aliased REP code mutation not invalidated");
    r = initial(0, (uintptr_t)alias + 1, 4, 0, 0);
    probe_stosb(&r);
    require(execute() == 0, "aliased REP code zeroing not invalidated");
    unmap(code, page);
    unmap(alias, page);
    close(fd);
    cases += 4;
}

int main(void)
{
    require(sizeof(uintptr_t) == 8, "requires an actual x86-64 Linux guest ELF");
    long p = sysconf(_SC_PAGESIZE);
    require(p == 4096, "requires x86 4-KiB base pages");
    page = p;
    bytes = 8 * page;
    struct sigaction action = {.sa_sigaction = string_signal_entry, .sa_flags = SA_SIGINFO};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSEGV, &action, NULL) || sigaction(SIGTRAP, &action, NULL))
        fail("sigaction");
    unsigned char *a = mapping(ADDRESS_A, bytes), *b = mapping(ADDRESS_B, bytes);
    matrix(a, b);
    overlap(a, a);
    aliases();
    faults();
    permissions_cow_remap(&a, b);
    fallbacks(a, b);
    debug_steps(a, b);
    self_modifying_code();
    unmap(a, bytes);
    unmap(b, bytes);
    printf("STING_STRINGS_PROBE_OK cases=%u widths=1,2,4,8 df=both zero=verified "
           "pages=verified high_tags=verified overlap=verified shared_alias=verified "
           "fault_priority=verified partial_progress=verified permissions=verified "
           "cow=verified remap=verified addr32=verified gs=verified tf=verified smc=verified\n",
           cases);
    return 0;
}
