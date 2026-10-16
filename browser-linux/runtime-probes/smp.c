#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#if !defined(__x86_64__)
#error "This probe must run as an x86_64 Linux ELF consumer"
#endif

/* Compile/run in the real two-vCPU guest:
 * cc -O2 -std=gnu11 -march=x86-64 -pthread /hot/smp.c -o /tmp/smp
 * /tmp/smp
 * Code writers and executors rendezvous; no thread executes changing bytes.
 * A one-vCPU runtime is an error, not a skipped or simulated SMP result.
 */
#define LOCK_ROUNDS 32768
#define ORDER_ROUNDS 2048
#define CODE_ROUNDS 32
#define HOT_CALLS 4096

static pthread_barrier_t rendezvous;
static int cpus[2];
static _Atomic uint64_t increments;
static _Atomic unsigned sequence;
static uint64_t payload[8];
static _Atomic unsigned stores[2];
static unsigned observed[2];
static struct __attribute__((packed, aligned(64))) {
    unsigned char padding[63];
    uint64_t value;
} split_lock;
static unsigned char *writable, *executable;
static size_t page;

static void require(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "SMP_FAIL %s errno=%d\n", message, errno);
        exit(EXIT_FAILURE);
    }
}

static void sync_threads(void)
{
    int rc = pthread_barrier_wait(&rendezvous);
    require(rc == 0 || rc == PTHREAD_BARRIER_SERIAL_THREAD, "thread barrier");
}

static void pin(unsigned id)
{
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    CPU_SET(cpus[id], &affinity);
    require(sched_setaffinity(0, sizeof(affinity), &affinity) == 0,
            "pin worker to a distinct guest CPU");
    require(sched_getcpu() == cpus[id], "worker affinity did not take effect");
}

static void serialize_code(void)
{
    uint32_t a = 0, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d)
                     : : "memory");
}

__attribute__((noinline)) static uint32_t execute_code(void)
{
    typedef uint32_t (*function)(void);
    __asm__ volatile("" : : : "memory");
    return ((function)(uintptr_t)(executable + page - 2))();
}

static void *worker(void *argument)
{
    unsigned id = (unsigned)(uintptr_t)argument;
    pin(id);
    sync_threads();
    for (unsigned round = 0; round < LOCK_ROUNDS; round++) {
        atomic_fetch_add_explicit(&increments, 1, memory_order_seq_cst);
    }
    /* Exercise x86's legal misaligned locked 64-bit operation.  Do not express
     * it as a misaligned C11 atomic (which would make the consumer undefined).
     */
    for (unsigned round = 0; round < 64; round++) {
        uint64_t one = 1;
        __asm__ volatile("lock xaddq %0, %1"
                         : "+r"(one), "+m"(split_lock.value) : : "memory", "cc");
    }
    sync_threads();

    /* Release/acquire must order ordinary 64-bit payload accesses as well as
     * the synchronization word.  Each value is checked by the other CPU.
     */
    for (unsigned round = 0; round < ORDER_ROUNDS; round++) {
        unsigned turn = round * 2;
        if (id == 0) {
            while (atomic_load_explicit(&sequence, memory_order_acquire) != turn)
                __asm__ volatile("pause");
            for (unsigned i = 0; i < 8; i++)
                payload[i] = (UINT64_C(0xdecafbad) << 32) | (round * 8 + i);
            atomic_store_explicit(&sequence, turn + 1, memory_order_release);
            while (atomic_load_explicit(&sequence, memory_order_acquire) != turn + 2)
                __asm__ volatile("pause");
        } else {
            while (atomic_load_explicit(&sequence, memory_order_acquire) != turn + 1)
                __asm__ volatile("pause");
            for (unsigned i = 0; i < 8; i++)
                require(payload[i] == ((UINT64_C(0xdecafbad) << 32) |
                                      (round * 8 + i)), "release/acquire payload");
            atomic_store_explicit(&sequence, turn + 2, memory_order_release);
        }
    }
    sync_threads();

    /* Store buffering with an explicit MFENCE may never observe (0, 0).
     * Relaxed atomics compile to ordinary aligned x86 loads/stores; the fence
     * is intentionally separate, exercising the TCG memory-barrier opcode.
     */
    for (unsigned round = 0; round < ORDER_ROUNDS; round++) {
        atomic_store_explicit(&stores[id], 0, memory_order_relaxed);
        sync_threads();
        atomic_store_explicit(&stores[id], 1, memory_order_relaxed);
        __asm__ volatile("mfence" : : : "memory");
        observed[id] = atomic_load_explicit(&stores[1 - id], memory_order_relaxed);
        sync_threads();
        require(observed[0] != 0 || observed[1] != 0, "MFENCE store buffering");
        sync_threads();
    }

    /* The instruction starts on one page but every mutation below touches
     * only its second page. Both CPUs cache and execute the same physical TB
     * via an RX alias while CPU0 writes through a distinct shared RW alias.
     */
    for (unsigned round = 0; round < CODE_ROUNDS; round++) {
        uint32_t cookie = UINT32_C(0x5100005a) | (round << 8);
        if (id == 0)
            memcpy(writable + page, (unsigned char *)&cookie + 1, 3);
        sync_threads();
        serialize_code();
        for (unsigned call = 0; call < HOT_CALLS; call++)
            require(execute_code() == cookie, "cross-vCPU second-page alias SMC");
        sync_threads();
    }
    return NULL;
}

__attribute__((noinline)) static void run_cycles(uint64_t count)
{
    while (count--)
        __asm__ volatile("pause" : : : "memory");
}

static void cancellation(void)
{
    int ready[2];
    require(pipe(ready) == 0, "cancellation pipe");
    pid_t child = fork();
    require(child >= 0, "cancellation fork");
    if (child == 0) {
        close(ready[0]);
        pin(0);
        run_cycles(UINT64_C(100000));
        const unsigned char token = 0xa5;
        require(write(ready[1], &token, 1) == 1, "cancellation ready");
        run_cycles(UINT64_MAX);
        _exit(99);
    }
    close(ready[1]);
    pin(1);
    unsigned char token;
    ssize_t received;
    do {
        received = read(ready[0], &token, 1);
    } while (received < 0 && errno == EINTR);
    require(received == 1 && token == 0xa5, "cancellation handshake");
    close(ready[0]);
    require(kill(child, SIGTERM) == 0, "cancel hot CPU loop");
    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    require(waited == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM,
            "hot CPU loop ignored cancellation");
}

int main(void)
{
    cpu_set_t available;
    require(sched_getaffinity(0, sizeof(available), &available) == 0,
            "read guest CPU affinity");
    unsigned found = 0;
    for (unsigned cpu = 0; cpu < CPU_SETSIZE && found < 2; cpu++) {
        if (CPU_ISSET(cpu, &available))
            cpus[found++] = (int)cpu;
    }
    require(found == 2, "two online guest CPUs are required");
    long page_size = sysconf(_SC_PAGESIZE);
    require(page_size > 0, "read page size");
    page = (size_t)page_size;
    char name[] = "/tmp/sting-smp-code-XXXXXX";
    int fd = mkstemp(name);
    require(fd >= 0 && unlink(name) == 0, "create isolated shared code backing");
    require(ftruncate(fd, (off_t)(page * 2)) == 0, "size shared code backing");
    writable = mmap(NULL, page * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    executable = mmap(NULL, page * 2, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    require(writable != MAP_FAILED && executable != MAP_FAILED,
            "map distinct shared RW and RX code aliases");
    require(close(fd) == 0, "close shared code backing");
    writable[page - 2] = 0xb8; /* mov eax, imm32; ret */
    uint32_t initial = UINT32_C(0x5100005a);
    memcpy(writable + page - 1, &initial, sizeof(initial));
    writable[page + 3] = 0xc3;
    require(pthread_barrier_init(&rendezvous, NULL, 2) == 0, "initialize barrier");
    pthread_t workers[2];
    for (unsigned id = 0; id < 2; id++)
        require(pthread_create(&workers[id], NULL, worker, (void *)(uintptr_t)id) == 0,
                "start SMP worker");
    for (unsigned id = 0; id < 2; id++)
        require(pthread_join(workers[id], NULL) == 0, "join SMP worker");
    require(atomic_load(&increments) == UINT64_C(2) * LOCK_ROUNDS,
            "lost aligned locked increments");
    require(split_lock.value == 128, "lost split locked increments");
    require(pthread_barrier_destroy(&rendezvous) == 0, "destroy barrier");
    require(munmap(writable, page * 2) == 0 && munmap(executable, page * 2) == 0,
            "unmap shared code aliases");
    cancellation();
    printf("SMP_OK cpus=%d,%d increments=%" PRIu64
           " split_locks=%" PRIu64 " order_rounds=%u code_calls=%u cancellation=SIGTERM\n",
           cpus[0], cpus[1], atomic_load(&increments), split_lock.value,
           ORDER_ROUNDS, 2 * CODE_ROUNDS * HOT_CALLS);
    return EXIT_SUCCESS;
}
