#ifndef STING_PLATFORM_H
#define STING_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

int st_random_bytes(void *buffer, size_t size);
int st_pipe_cloexec(int fds[2]);
int st_socket_cloexec(int domain, int type, int protocol, bool nonblock);
int st_accept_cloexec(int listener, bool nonblock);
/* Absolute path of the running executable, independent of argv[0]/cwd/PATH.
 * Includes NUL on success. On failure returns -1/errno and leaves out unchanged.
 * A path is not an executable identity/authorization or TOCTOU guarantee. */
int st_executable_path(char *out, size_t capacity);

#endif
