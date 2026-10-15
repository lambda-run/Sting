#define _GNU_SOURCE 1
#include <emscripten.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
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

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    signal(SIGPIPE, SIG_IGN);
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
