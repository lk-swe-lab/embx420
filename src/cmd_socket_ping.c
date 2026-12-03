/* Summary: Query a local Unix stream service.
 * Purpose: Send one bounded status request and print its reply.
 */
#define _POSIX_C_SOURCE 200809L
#include "cmd_socket_ping.h" /* cmd_spec_t, FILE, stdio functions. */
#include <errno.h> /* errno and error codes. */
#include <poll.h> /* poll, pollfd, POLLIN, POLLOUT. */
#include <stddef.h> /* offsetof. */
#include <stdint.h> /* int64_t. */
#include <string.h> /* memcpy, memchr, memcmp, strcmp, strerror, strnlen. */
#include <sys/socket.h> /* socket, connect, getsockopt, send, recv. */
#include <sys/un.h> /* sockaddr_un. */
#include <time.h> /* clock_gettime, timespec, CLOCK_MONOTONIC. */
#include <unistd.h> /* close. */

enum {
    TEXT_MAX = 256,
    PREFIX_SIZE = 3,
    FRAME_MAX = TEXT_MAX + PREFIX_SIZE + 1,
};
static const char request[] = "PING\n";

/* Purpose: Read monotonic time in nanoseconds.
 * Args: none.
 * Rets: nanoseconds, or -1 with errno on failure.
 */
static int64_t ping_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
        return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/* Purpose: Wait for I/O without extending the exchange deadline.
 * Args: fd is the socket; events is the poll mask; end is absolute ns.
 * Rets: 0 on readiness or -1 with errno. The I/O call checks hangup/errors.
 */
static int ping_wait(int fd, short events, int64_t end)
{
    struct pollfd pfd = { .fd = fd, .events = events };
    for (;;) {
        int64_t now = ping_now();
        if (now < 0)
            return -1;
        if (now >= end) {
            errno = ETIMEDOUT;
            return -1;
        }
        int ms = (int)((end - now + 999999) / 1000000);
        int ready = poll(&pfd, 1, ms);
        if (ready > 0) {
            now = ping_now();
            if (now < 0)
                return -1;
            if (now < end)
                return 0;
            errno = ETIMEDOUT;
            return -1;
        }
        if (ready < 0 && errno != EINTR)
            return -1;
    }
}

/* Purpose: Connect once and check the result of an asynchronous connect.
 * Args: fd is the socket, addr/size its destination, end the deadline in ns.
 * Rets: 0 on success or -1 with errno.
 * Notes: A full Unix listen queue (EAGAIN on Linux) is a connection error.
 */
static int ping_connect(int fd, const struct sockaddr_un *addr, socklen_t size,
                        int64_t end)
{
    if (connect(fd, (const struct sockaddr *)addr, size) == 0)
        return 0;
    if (errno != EINPROGRESS || ping_wait(fd, POLLOUT, end) < 0)
        return -1;
    int error;
    socklen_t length = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0)
        return -1;
    if (error != 0) {
        errno = error;
        return -1;
    }
    return 0;
}

/* Purpose: Send the fixed request, with no SIGPIPE if the peer closes.
 * Args: fd is the connected socket; end is the absolute deadline in ns.
 * Rets: 0 on success or -1 with errno.
 */
static int ping_send(int fd, int64_t end)
{
    size_t sent = 0;
    while (sent < sizeof(request) - 1) {
        if (ping_wait(fd, POLLOUT, end) < 0)
            return -1;
        ssize_t n = send(fd, request + sent, sizeof(request) - 1 - sent,
                         MSG_NOSIGNAL);
        if (n > 0)
            sent += (size_t)n;
        else if (n == 0) {
            errno = EPIPE;
            return -1;
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return -1;
    }
    return 0;
}

/* Purpose: Read and validate the first complete reply line.
 * Args: fd is the socket; frame has FRAME_MAX bytes; end is absolute ns.
 * Rets: Number of validated bytes including LF, or -1 with errno.
 */
static int ping_reply(int fd, char frame[FRAME_MAX], int64_t end)
{
    size_t used = 0;
    while (used < FRAME_MAX) {
        if (ping_wait(fd, POLLIN, end) < 0)
            return -1;
        ssize_t n = recv(fd, frame + used, FRAME_MAX - used, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = ENODATA;
            return -1;
        }
        const char *lf = memchr(frame + used, '\n', (size_t)n);
        if (lf != NULL) {
            size_t len = (size_t)(lf - frame);
            if (len > PREFIX_SIZE && !memcmp(frame, "OK ", PREFIX_SIZE)) {
                size_t i = PREFIX_SIZE;
                while (i < len && frame[i] >= ' ' && frame[i] <= '~')
                    ++i;
                if (i == len)
                    return (int)(len + 1);
            }
            errno = EPROTO;
            return -1;
        }
        used += (size_t)n;
    }
    errno = EMSGSIZE;
    return -1;
}

/* Purpose: Show the client grammar and limits.
 * Args: out is a borrowed stream.
 * Rets: void.
 */
static void ping_usage(FILE *out)
{
    fputs("Usage: socket-ping SOCKET\n"
          "       socket-ping -h | --help\n"
          "Read one status line from an absolute Unix socket path.\n"
          "Send PING; read OK and 1 to 256 printable ASCII bytes.\n"
          "The exchange has one second and does not reconnect.\n", out);
}

/* Purpose: Report a failed operation without printing untrusted bytes.
 * Args: operation is a static label; message describes the error.
 * Rets: Command failure status 1.
 */
static int ping_error(const char *operation, const char *message)
{
    fprintf(stderr, "socket-ping: %s: %s\n", operation, message);
    return 1;
}

/* Purpose: Run one query or show help.
 * Args: argc and argv are borrowed invocation arguments.
 * Rets: 0 for success, 1 for I/O failure, 2 for invalid arguments.
 */
static int ping_run(int argc, char **argv)
{
    if (argc == 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) {
        ping_usage(stdout);
        return fflush(stdout) == 0 && !ferror(stdout) ? 0 : 1;
    }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    size_t len = argc == 2 ? strnlen(argv[1], sizeof(addr.sun_path)) : 0;
    if (len < 2 || len == sizeof(addr.sun_path) || argv[1][0] != '/') {
        fputs("socket-ping: expected an absolute Unix socket path\n", stderr);
        return 2;
    }
    memcpy(addr.sun_path, argv[1], len + 1);
    socklen_t size =
        (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len + 1);
    int64_t start = ping_now();
    if (start < 0)
        return ping_error("clock", strerror(errno));
    int64_t end = start + 1000000000;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return ping_error("socket", strerror(errno));

    const char *operation = "connect";
    char frame[FRAME_MAX];
    int count = -1;
    if (ping_connect(fd, &addr, size, end) == 0) {
        operation = "send";
        if (ping_send(fd, end) == 0) {
            operation = "receive";
            count = ping_reply(fd, frame, end);
        }
    }
    int error = errno;
    close(fd);
    if (count < 0) {
        const char *message = strerror(error);
        if (error == ETIMEDOUT)
            message = "exchange timed out";
        else if (!strcmp(operation, "receive")) {
            if (error == ENODATA)
                message = "incomplete reply";
            else if (error == EPROTO)
                message = "malformed reply";
            else if (error == EMSGSIZE)
                message = "reply exceeds 256 bytes";
        }
        return ping_error(operation, message);
    }
    size_t bytes = (size_t)(count - PREFIX_SIZE);
    if (fwrite(frame + PREFIX_SIZE, 1, bytes, stdout) != bytes ||
        fflush(stdout) != 0)
        return ping_error("stdout", strerror(errno));
    return 0;
}

const cmd_spec_t cmd_socket_ping_spec = {
    .name = "socket-ping",
    .summary = "Read one status line from a local Unix socket.",
    .long_help = NULL,
    .run = ping_run,
    .print_usage = ping_usage,
    .visit_metadata = NULL,
};
