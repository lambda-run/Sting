#define _GNU_SOURCE 1
#include <emscripten.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "POLL_FAIL line=%d errno=%d: %s\n", __LINE__, errno, #test); return 1; } } while (0)

static double milliseconds(void)
{
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return value.tv_sec * 1000.0 + value.tv_nsec / 1000000.0;
}

static void *write_later(void *argument)
{
    int fd = *(int *)argument;
    usleep(25000);
    char value = 'x';
    return (void *)(long)(write(fd, &value, 1) != 1);
}

struct waiter { int fd; int result; short events; };
static void *wait_for_pipe(void *argument)
{
    struct waiter *waiter = argument;
    struct pollfd fd = { .fd = waiter->fd, .events = POLLIN };
    waiter->result = poll(&fd, 1, 2000);
    waiter->events = fd.revents;
    return NULL;
}

#define LAZY_SIZE 65539
struct lazy_reader { pthread_barrier_t *barrier; int mapped; };

static int read_lazy_file(struct lazy_reader *reader)
{
    int wait = pthread_barrier_wait(reader->barrier);
    CHECK(wait == 0 || wait == PTHREAD_BARRIER_SERIAL_THREAD);
    int fd = open("/sting-lazy-fs/payload", O_RDONLY);
    CHECK(fd >= 0);
    if (reader->mapped) {
        const unsigned char *bytes = mmap(NULL, LAZY_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
        CHECK(bytes != MAP_FAILED);
        for (size_t i = 0; i < LAZY_SIZE; ++i) CHECK(bytes[i] == (unsigned char)(i * 37 + 13));
        CHECK(munmap((void *)bytes, LAZY_SIZE) == 0);
    } else {
        unsigned char bytes[257];
        size_t offset = 0;
        while (offset < LAZY_SIZE) {
            ssize_t count = read(fd, bytes, sizeof(bytes));
            CHECK(count > 0 && (size_t)count <= LAZY_SIZE - offset);
            for (ssize_t i = 0; i < count; ++i) CHECK(bytes[i] == (unsigned char)((offset + i) * 37 + 13));
            offset += count;
        }
        CHECK(read(fd, bytes, sizeof(bytes)) == 0);
        CHECK(lseek(fd, -3, SEEK_END) == LAZY_SIZE - 3);
        CHECK(read(fd, bytes, sizeof(bytes)) == 3);
        for (size_t i = 0; i < 3; ++i) CHECK(bytes[i] == (unsigned char)((LAZY_SIZE - 3 + i) * 37 + 13));
    }
    CHECK(close(fd) == 0);
    return 0;
}

static void *open_lazy_file(void *argument)
{
    return (void *)(intptr_t)read_lazy_file(argument);
}

static int exercise_lazy_files(void)
{
    struct stat metadata;
    CHECK(stat("/sting-lazy-fs/payload", &metadata) == 0 && S_ISREG(metadata.st_mode) && metadata.st_size == LAZY_SIZE);
    errno = 0;
    CHECK(open("/sting-lazy-fs/payload", O_WRONLY) == -1 && (errno == EROFS || errno == EACCES));
    CHECK(MAIN_THREAD_EM_ASM_INT({ return Module['lazyProbeFetches'].payload; }) == 0);
    pthread_barrier_t barrier;
    CHECK(pthread_barrier_init(&barrier, NULL, 3) == 0);
    struct lazy_reader one = {&barrier, 0}, two = {&barrier, 1};
    pthread_t first, second;
    CHECK(pthread_create(&first, NULL, open_lazy_file, &one) == 0);
    CHECK(pthread_create(&second, NULL, open_lazy_file, &two) == 0);
    int wait = pthread_barrier_wait(&barrier);
    CHECK(wait == 0 || wait == PTHREAD_BARRIER_SERIAL_THREAD);
    void *first_result, *second_result;
    CHECK(pthread_join(first, &first_result) == 0 && first_result == NULL);
    CHECK(pthread_join(second, &second_result) == 0 && second_result == NULL);
    CHECK(pthread_barrier_destroy(&barrier) == 0);
    CHECK(MAIN_THREAD_EM_ASM_INT({ return Module['lazyProbeFetches'].payload; }) == 1);
    int cached = open("/sting-lazy-fs/payload", O_RDONLY);
    CHECK(cached >= 0 && close(cached) == 0);
    CHECK(MAIN_THREAD_EM_ASM_INT({ return Module['lazyProbeFetches'].payload; }) == 1);
    CHECK(stat("/sting-lazy-fs/missing", &metadata) == 0 && metadata.st_size == 7);
    CHECK(MAIN_THREAD_EM_ASM_INT({ return Module['lazyProbeFetches'].missing; }) == 0);
    errno = 0;
    CHECK(open("/sting-lazy-fs/missing", O_RDONLY) == -1 && errno == EIO);
    errno = 0;
    CHECK(open("/sting-lazy-fs/missing", O_RDONLY) == -1 && errno == EIO);
    CHECK(MAIN_THREAD_EM_ASM_INT({ return Module['lazyProbeFetches'].missing; }) == 1);
    printf("STING_LAZY_FS_PROBE_OK metadata-readonly single-fetch concurrent-open read-mmap eof cached-error\n");
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
    CHECK(mkdir("/sting-native-fs", 0700) == 0);
    int directory = open("/sting-native-fs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_NONBLOCK);
    CHECK(directory >= 0);
    int file = openat(directory, "payload", O_CREAT | O_EXCL | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    CHECK(file >= 0);
    CHECK(write(file, "base", 4) == 4);
    int original_flags = fcntl(file, F_GETFL);
    CHECK(original_flags >= 0);
    CHECK(fcntl(file, F_SETFL, original_flags | O_APPEND | O_NONBLOCK) == 0);
    CHECK((fcntl(file, F_GETFL) & (O_ACCMODE | O_APPEND | O_NONBLOCK)) == (O_RDWR | O_APPEND | O_NONBLOCK));
    CHECK(lseek(file, 0, SEEK_SET) == 0 && write(file, "+append", 7) == 7);
    char contents[11];
    CHECK(pread(file, contents, sizeof(contents), 0) == sizeof(contents));
    CHECK(memcmp(contents, "base+append", sizeof(contents)) == 0);
    CHECK(symlink("payload", "/sting-native-fs/link") == 0);
    errno = 0;
    CHECK(openat(directory, "link", O_RDONLY | O_NOFOLLOW) == -1 && errno == ELOOP);
    CHECK(unlinkat(directory, "link", 0) == 0 && unlinkat(directory, "payload", 0) == 0);
    errno = 0;
    CHECK(openat(directory, "payload", O_RDONLY) == -1 && errno == ENOENT);
    CHECK(close(file) == 0 && close(directory) == 0 && rmdir("/sting-native-fs") == 0);
    printf("STING_NATIVE_FS_PROBE_OK\n");
    CHECK(exercise_lazy_files() == 0);

    int pipefd[2];
    CHECK(pipe(pipefd) == 0);
    struct pollfd set[2] = {{ .fd = STDIN_FILENO, .events = POLLIN }, { .fd = pipefd[0], .events = POLLIN }};
    CHECK(poll(set, 2, 0) == 0);
    CHECK(set[0].revents == 0 && set[1].revents == 0);
    struct pollfd negative = { .fd = -1, .events = POLLIN, .revents = -1 };
    CHECK(poll(&negative, 1, 0) == 0 && negative.revents == 0);
    int invalid = dup(pipefd[0]);
    CHECK(invalid >= 0 && close(invalid) == 0);
    struct pollfd bad = { .fd = invalid, .events = 0 };
    CHECK(poll(&bad, 1, 0) == 1 && (bad.revents & POLLNVAL));
    double started = milliseconds();
    CHECK(poll(NULL, 0, 25) == 0);
    double elapsed = milliseconds() - started;
    CHECK(elapsed >= 20 && elapsed < 2000);
    printf("finite_empty_ms=%.3f\n", elapsed);

    pthread_t writer;
    CHECK(pthread_create(&writer, NULL, write_later, &pipefd[1]) == 0);
    CHECK(poll(set, 2, 2000) == 1);
    CHECK(set[0].revents == 0 && (set[1].revents & POLLIN));
    char value;
    CHECK(read(pipefd[0], &value, 1) == 1 && value == 'x');
    void *writer_status;
    CHECK(pthread_join(writer, &writer_status) == 0 && writer_status == NULL);

    CHECK(pthread_create(&writer, NULL, write_later, &pipefd[1]) == 0);
    CHECK(poll(set, 2, -1) == 1 && (set[1].revents & POLLIN));
    CHECK(pthread_join(writer, &writer_status) == 0 && writer_status == NULL);
    struct pollfd duplicates[2] = {{ .fd = pipefd[0], .events = POLLRDNORM }, { .fd = pipefd[0], .events = POLLIN }};
    CHECK(poll(duplicates, 2, 0) == 2 && (duplicates[0].revents & POLLRDNORM) && (duplicates[1].revents & POLLIN));
    CHECK(read(pipefd[0], &value, 1) == 1);
    int duplicate_writer = dup(pipefd[1]);
    CHECK(duplicate_writer >= 0 && close(pipefd[1]) == 0);
    CHECK(poll(&set[1], 1, 0) == 0);
    CHECK(close(duplicate_writer) == 0);
    CHECK(poll(&set[1], 1, 0) == 1 && (set[1].revents & POLLHUP));
    CHECK(read(pipefd[0], &value, 1) == 0);
    CHECK(close(pipefd[0]) == 0);

    int first[2], second[2];
    CHECK(pipe(first) == 0 && pipe(second) == 0);
    struct waiter one = { .fd = first[0] }, two = { .fd = second[0] };
    pthread_t first_waiter, second_waiter;
    CHECK(pthread_create(&first_waiter, NULL, wait_for_pipe, &one) == 0);
    CHECK(pthread_create(&second_waiter, NULL, wait_for_pipe, &two) == 0);
    usleep(25000);
    CHECK(write(first[1], "a", 1) == 1 && write(second[1], "b", 1) == 1);
    CHECK(pthread_join(first_waiter, NULL) == 0 && pthread_join(second_waiter, NULL) == 0);
    CHECK(one.result == 1 && (one.events & POLLIN) && two.result == 1 && (two.events & POLLIN));
    CHECK(close(first[0]) == 0 && close(first[1]) == 0 && close(second[0]) == 0 && close(second[1]) == 0);

    MAIN_THREAD_ASYNC_EM_ASM({ setTimeout(function() { Module['stingPollCancel'](); }, 25); });
    errno = 0;
    CHECK(poll(NULL, 0, 1000) == -1 && errno == EINTR);
    printf("STING_POLL_PROBE_OK\n");
    return 0;
}
