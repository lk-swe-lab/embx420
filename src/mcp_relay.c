/* Summary: Copy bytes between stdio and a private AiShell socket.
 * Purpose: Let an MCP client use the live host without a Python relay.
 */
#define _GNU_SOURCE
#include "linux_portability.h" /* Missing-libc secure wipe. */
#include <errno.h>      /* errno, EINTR, EAGAIN, EINPROGRESS */
#include <fcntl.h>      /* open, openat, fcntl, AT_SYMLINK_NOFOLLOW */
#include <limits.h>     /* PIPE_BUF */
#include <poll.h>       /* poll, struct pollfd, POLL* */
#include <signal.h>     /* sigaction, sigemptyset, SIGPIPE, SIG_IGN */
#include <stdint.h>     /* int64_t */
#include <stdio.h>      /* snprintf, fputs, stderr */
#include <string.h>     /* explicit_bzero */
#include <sys/socket.h> /* socket, connect, getsockopt, send, recv, shutdown */
#include <sys/stat.h>   /* fstat, fstatat, S_IF*, S_IMODE (mode bits) */
#include <sys/un.h>     /* struct sockaddr_un */
#include <time.h>      /* clock_gettime, struct timespec, CLOCK_MONOTONIC */
#include <unistd.h>    /* read, write, close, geteuid, STD*_FILENO */

#define TOKEN_BYTES 32
#define ADMIT_MS 3000

struct chunk {
    unsigned char data[PIPE_BUF];
    size_t start, end;
};

/* Purpose: Check endpoint file type, owner and exact permission bits.
 * Args: st is file metadata; type and mode are the required mode bits.
 * Rets: 1 on match, 0 otherwise.
 */
static int owned(const struct stat *st, mode_t type, mode_t mode)
{
    return st->st_uid == geteuid() && (st->st_mode & S_IFMT) == type &&
           (st->st_mode & 07777) == mode;
}

/* Purpose: Read an exact-length credential without following a link.
 * Args: dir is the pinned run directory; key holds TOKEN_BYTES + 1 bytes.
 * Rets: 0 on success, -1 on failure.
 */
static int read_key(int dir, unsigned char *key)
{
    int fd = openat(dir, "relay.token",
                    O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    size_t used = 0;
    int result = -1;
    if (!fstat(fd, &st) && owned(&st, S_IFREG, 0600)) {
        while (used <= TOKEN_BYTES) {
            ssize_t n = read(fd, key + used, TOKEN_BYTES + 1 - used);
            if (n > 0)
                used += (size_t)n;
            else if (!n) {
                result = used == TOKEN_BYTES ? 0 : -1;
                break;
            } else if (errno != EINTR)
                break;
        }
    }
    close(fd);
    return result;
}

/* Purpose: Get the monotonic time for an admission deadline.
 * Args: none.
 * Rets: milliseconds, or -1 on clock failure.
 */
static int64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return -1;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Purpose: Wait for socket readiness within the admission deadline.
 * Args: fd is the socket; events is the poll mask; due is the deadline.
 * Rets: 0 on readiness, -1 on timeout or error.
 */
static int wait_until(int fd, short events, int64_t due)
{
    struct pollfd p = {fd, events, 0};
    for (;;) {
        int64_t now = now_ms();
        if (now < 0 || now >= due)
            return -1;
        int n = poll(&p, 1, (int)(due - now));
        if (n > 0)
            return p.revents & events ? 0 : -1;
        if (n == 0 || errno != EINTR)
            return -1;
    }
}

/* Purpose: Connect, verify the server UID, and complete admission.
 * Args: fd is a nonblocking socket; addr is its destination; key is the token.
 * Rets: 0 for a valid ACK, -1 otherwise.
 */
static int handshake(int fd, const struct sockaddr_un *addr,
                     const unsigned char *key)
{
    int64_t now = now_ms();
    if (now < 0)
        return -1;
    int64_t due = now + ADMIT_MS;
    if (connect(fd, (const struct sockaddr *)addr, sizeof(*addr))) {
        int error;
        socklen_t size = sizeof(error);
        if (errno != EINPROGRESS || wait_until(fd, POLLOUT, due) ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) || error)
            return -1;
    }
    struct ucred peer;
    socklen_t size = sizeof(peer);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) ||
        size != sizeof(peer) || peer.uid != geteuid())
        return -1;
    size_t used = 0;
    while (used < TOKEN_BYTES) {
        if (wait_until(fd, POLLOUT, due))
            return -1;
        ssize_t n = send(fd, key + used, TOKEN_BYTES - used, 0);
        if (n > 0)
            used += (size_t)n;
        else if (!n || (errno != EINTR && errno != EAGAIN))
            return -1;
    }
    for (;;) {
        unsigned char ack;
        if (wait_until(fd, POLLIN, due))
            return -1;
        ssize_t n = recv(fd, &ack, 1, 0);
        if (n == 1)
            return ack == 1 ? 0 : -1;
        if (!n || (errno != EINTR && errno != EAGAIN))
            return -1;
    }
}

/* Purpose: Open the endpoint in the private current directory.
 * Args: fd is a nonblocking socket.
 * Rets: 0 after admission, -1 on failure.
 */
static int admit(int fd)
{
    int dir = open(".", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0)
        return -1;
    struct stat st;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    unsigned char key[TOKEN_BYTES + 1];
    int result = -1;
    int n = snprintf(addr.sun_path, sizeof(addr.sun_path),
                     "/proc/self/fd/%d/mcp.sock", dir);
    if (n > 0 && (size_t)n < sizeof(addr.sun_path) &&
        !fstat(dir, &st) && owned(&st, S_IFDIR, 0700) &&
        !fstatat(dir, "mcp.sock", &st, AT_SYMLINK_NOFOLLOW) &&
        owned(&st, S_IFSOCK, 0600) && !read_key(dir, key))
        result = handshake(fd, &addr, key);
    explicit_bzero(key, sizeof(key));
    close(dir);
    return result;
}

/* Purpose: Advance one direction after its output descriptor is ready.
 * Args: fd is the destination; buf contains pending bytes.
 * Rets: 0 on progress or a retryable error, -1 on failure.
 */
static int flush_chunk(int fd, struct chunk *buf)
{
    ssize_t n = write(fd, buf->data + buf->start, buf->end - buf->start);
    if (n <= 0)
        return n < 0 && (errno == EINTR || errno == EAGAIN) ? 0 : -1;
    buf->start += (size_t)n;
    if (buf->start == buf->end)
        buf->start = buf->end = 0;
    return 0;
}

/* Purpose: Fill an empty chunk after its input descriptor is ready.
 * Args: fd is the source; buf receives bytes.
 * Rets: 1 on EOF, 0 on progress or retryable error, -1 on failure.
 */
static int fill_chunk(int fd, struct chunk *buf)
{
    ssize_t n = read(fd, buf->data, sizeof(buf->data));
    if (n < 0)
        return errno == EINTR || errno == EAGAIN ? 0 : -1;
    buf->end = (size_t)n;
    return n == 0;
}

/* Purpose: Copy both byte streams with bounded space and no protocol parsing.
 * Args: fd is the admitted nonblocking socket.
 * Rets: 0 after peer EOF and output drain, -1 on I/O failure.
 * Notes: The MCP client uses pipes for stdio. Do not change inherited flags.
 */
static int relay(int fd)
{
    struct chunk up = {0}, down = {0};
    int input_done = 0, peer_done = 0, socket_failed = 0;
    while (!peer_done || down.end) {
        short events = 0;
        if (!peer_done && !socket_failed && !down.end)
            events |= POLLIN;
        if (!peer_done && !socket_failed && up.end)
            events |= POLLOUT;
        struct pollfd p[] = {
            {!input_done && !peer_done && !socket_failed && !up.end
                 ? STDIN_FILENO : -1,
             POLLIN, 0},
            {down.end ? STDOUT_FILENO : -1, POLLOUT, 0},
            {events ? fd : -1, events, 0}
        };
        if (poll(p, 3, -1) < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (((p[0].revents | p[1].revents) & (POLLERR | POLLNVAL)) ||
            (p[2].revents & POLLNVAL))
            return -1;
        if (p[1].revents & POLLHUP)
            return -1;
        if ((p[1].revents & POLLOUT) && flush_chunk(STDOUT_FILENO, &down))
            return -1;
        if (p[2].revents & POLLERR)
            socket_failed = 1;
        if (socket_failed) {
            /* Stop polling the failed socket. Drain stdout before each
             * nonblocking read, then report failure at EOF or no progress.
             */
            if (!down.end) {
                int result;
                do {
                    result = fill_chunk(fd, &down);
                } while (!result && !down.end && errno == EINTR);
                if (!down.end)
                    return -1;
            }
            continue;
        }
        if (!down.end && (p[2].revents & (POLLIN | POLLHUP))) {
            peer_done = fill_chunk(fd, &down);
            if (peer_done < 0)
                return -1;
        }
        if (peer_done)
            continue;
        if (p[2].revents & POLLHUP)
            up.start = up.end = 0;
        if ((p[2].revents & POLLOUT) && up.end && flush_chunk(fd, &up))
            return -1;
        if (!(p[2].revents & POLLHUP) &&
            (p[0].revents & (POLLIN | POLLHUP))) {
            input_done = fill_chunk(STDIN_FILENO, &up);
            if (input_done < 0)
                return -1;
            if (input_done && shutdown(fd, SHUT_WR) && errno != ENOTCONN)
                return -1;
        }
    }
    return 0;
}

/* Purpose: Run one private stdio relay session without options.
 * Args: argc is the argument count; argv is unused.
 * Rets: 0 on clean EOF, 1 on failure with a generic stderr diagnostic.
 */
int main(int argc, char **argv)
{
    (void)argv;
    int result = -1;
    struct sigaction ignore = {.sa_handler = SIG_IGN};
    if (argc == 1 && fcntl(STDIN_FILENO, F_GETFD) >= 0 &&
        fcntl(STDOUT_FILENO, F_GETFD) >= 0 &&
        fcntl(STDERR_FILENO, F_GETFD) >= 0 &&
        !sigemptyset(&ignore.sa_mask) && !sigaction(SIGPIPE, &ignore, NULL)) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd >= 0) {
            if (!admit(fd))
                result = relay(fd);
            close(fd);
        }
    }
    if (result)
        fputs("aishell MCP relay closed\n", stderr);
    return result != 0;
}
