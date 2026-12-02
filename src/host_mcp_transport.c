#define _GNU_SOURCE
#include "host_mcp_transport.h" /* Local service API. */
#include "host_mcp.h"           /* Accepted frame handler and limits. */
#include "pkg_fs.h"             /* pkg_dir_open, pkg_dirs_disjoint. */
#include <errno.h>              /* errno, EINTR, ENOENT. */
#include <fcntl.h>              /* openat, O_*, AT_SYMLINK_NOFOLLOW. */
#include <poll.h>               /* poll, pollfd, POLL*. */
#include <stdint.h>             /* int64_t. */
#include <stdlib.h>             /* free. */
#include <stdio.h>              /* puts, fflush, snprintf, stdio streams. */
#include <string.h>             /* strcmp, memcpy, explicit_bzero. */
#include <sys/socket.h>         /* socket, bind, listen, SOCK_*, AF_UNIX. */
#include <sys/stat.h>           /* fstat, fstatat, umask, S_IS*. */
#include <sys/un.h>             /* sockaddr_un. */
#include <time.h>               /* clock_gettime, CLOCK_MONOTONIC. */
#include <unistd.h>             /* close, geteuid, read, readlink, unlinkat. */

#define SOCKET_NAME "mcp.sock"
#define TOKEN_SIZE 32u
#define STEP_MS 3000

static int directory = -1, workspace = -1, listener = -1, bound;
static struct stat bound_socket;
static unsigned char server_token[TOKEN_SIZE];
static struct {
    int fd;
    enum { TOKEN, ACK, FRAMES } phase;
    int64_t handshake_due, io_due;
    unsigned char token[TOKEN_SIZE];
    char frame[HOST_MCP_FRAME_MAX + 1];
    size_t used, sent;
    host_mcp_session session;
    host_mcp_reply reply;
} peer = {.fd = -1};

/* Purpose: Release the peer and all per-session data.
 * Args: none. Rets: void.
 */
static void close_peer(void)
{
    if (peer.fd >= 0)
        close(peer.fd);
    free(peer.reply.data);
    explicit_bzero(&peer, sizeof(peer));
    peer.fd = -1;
}

/* Purpose: Close the service and remove only its bound socket.
 * Args: none. Rets: 0 on success; 1 on cleanup failure.
 */
int host_mcp_stop(void)
{
    int status = 0;
    close_peer();
    if (bound) {
        struct stat current;
        if (fstatat(directory, SOCKET_NAME, &current, AT_SYMLINK_NOFOLLOW))
            status = errno != ENOENT;
        else if (S_ISSOCK(current.st_mode) &&
                 current.st_dev == bound_socket.st_dev &&
                 current.st_ino == bound_socket.st_ino)
            status = unlinkat(directory, SOCKET_NAME, 0) != 0;
        bound = 0;
    }
    if (listener >= 0)
        close(listener);
    if (directory >= 0)
        close(directory);
    if (workspace >= 0)
        close(workspace);
    listener = directory = workspace = -1;
    explicit_bzero(server_token, sizeof(server_token));
    if (status)
        fputs("aishell: cannot remove MCP socket\n", stderr);
    return status;
}

/* Purpose: Read the exact owner-private server credential.
 * Args: dir borrows a run directory descriptor. Rets: 0 or -1.
 */
static int read_token(int dir)
{
    int fd = openat(dir, "server.token",
                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return -1;
    unsigned char bytes[TOKEN_SIZE + 1];
    struct stat st;
    size_t size = 0;
    int status = -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 07777) != 0600)
        goto done;
    while (size < sizeof(bytes)) {
        ssize_t got = read(fd, bytes + size, sizeof(bytes) - size);
        if (got < 0)
            goto done;
        if (!got) {
            if (size == TOKEN_SIZE) {
                memcpy(server_token, bytes, TOKEN_SIZE);
                status = 0;
            }
            break;
        }
        size += (size_t)got;
    }
done:
    explicit_bzero(bytes, sizeof(bytes));
    return close(fd) ? -1 : status;
}

/* Purpose: Bind the fixed leaf relative to the verified directory.
 * Args: none. Rets: 0 or -1; caller cleans up on failure.
 * Notes: Linux has no bindat. Use procfs to anchor pathname resolution.
 * Umask changes only around bind, while there are no command workers.
 */
static int bind_listener(void)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    char dir_path[48], physical[sizeof(address.sun_path)];
    int n = snprintf(dir_path, sizeof(dir_path), "/proc/self/fd/%d", directory);
    if (n < 0 || (size_t)n >= sizeof(dir_path))
        return -1;
    ssize_t len = readlink(dir_path, physical, sizeof(physical));
    if (len < 0 || (size_t)len + sizeof("/" SOCKET_NAME) > sizeof(physical))
        return -1;
    n = snprintf(address.sun_path, sizeof(address.sun_path), "%s/%s", dir_path,
                 SOCKET_NAME);
    if (n < 0 || (size_t)n >= sizeof(address.sun_path))
        return -1;
    listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0)
        return -1;
    mode_t mask = umask(0177);
    int status = bind(listener, (struct sockaddr *)&address, sizeof(address));
    umask(mask);
    if (status)
        return -1;
    /* bind just created this leaf in the owner's private directory.
     * The listener pins the inode until after stop checks its identity. */
    if (fstatat(directory, SOCKET_NAME, &bound_socket, AT_SYMLINK_NOFOLLOW)) {
        if (errno != ENOENT)
            fputs("aishell: cannot confirm MCP socket cleanup\n", stderr);
        return -1;
    }
    if (!S_ISSOCK(bound_socket.st_mode) || bound_socket.st_uid != geteuid())
        return -1;
    bound = 1;
    return (bound_socket.st_mode & 07777) == 0600 ? listen(listener, 1) : -1;
}

/* Purpose: Enable MCP with a private run directory and optional workspace.
 * Args: path selects the run directory; work_path selects the workspace or
 *       is NULL. Both are borrowed local paths.
 * Rets: shell status.
 */
static int start(const char *path, const char *work_path)
{
    if (listener >= 0) {
        fputs("aishell: MCP service is already on\n", stderr);
        return 1;
    }
    struct stat st;
    if (geteuid() != 0 && (directory = pkg_dir_open(path)) >= 0 &&
        !fstat(directory, &st) && st.st_uid == geteuid() &&
        (st.st_mode & 07777) == 0700 && !read_token(directory) &&
        (!work_path || ((workspace = pkg_dir_open(work_path)) >= 0 &&
                        pkg_dirs_disjoint(directory, workspace))) &&
        !bind_listener())
        return 0;
    host_mcp_stop();
    fputs("aishell: cannot start MCP service\n", stderr);
    return 1;
}

/* Purpose: Get time for absolute deadlines, independent of wall time.
 * Args: none. Rets: Monotonic milliseconds or -1.
 */
static int64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return -1;
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Purpose: Accept at most one peer of the server's effective UID.
 * Args: now is monotonic milliseconds. Rets: void.
 */
static void accept_peer(int64_t now)
{
    int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0) {
        if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED) {
            fputs("aishell: MCP listener failed\n", stderr);
            host_mcp_stop();
        }
        return;
    }
    struct ucred credentials;
    socklen_t size = sizeof(credentials);
    if (peer.fd >= 0 ||
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) ||
        size != sizeof(credentials) || credentials.uid != geteuid()) {
        close(fd);
        return;
    }
    peer.fd = fd;
    peer.handshake_due = now + STEP_MS;
}

/* Purpose: Close on EOF or a permanent socket error.
 * Args: count is the most recent socket result. Rets: 1 for progress.
 */
static int progressed(ssize_t count)
{
    if (count > 0)
        return 1;
    if (count == 0 || (errno != EINTR && errno != EAGAIN))
        close_peer();
    return 0;
}

/* Purpose: Read only the private preamble, then check all credential bytes.
 * Args: none. Rets: void.
 */
static void receive_token(void)
{
    ssize_t got =
        recv(peer.fd, peer.token + peer.used, TOKEN_SIZE - peer.used, 0);
    if (!progressed(got))
        return;
    peer.used += (size_t)got;
    if (peer.used != TOKEN_SIZE)
        return;
    unsigned char different = 0;
    for (size_t i = 0; i < TOKEN_SIZE; ++i)
        different |= peer.token[i] ^ server_token[i];
    explicit_bzero(peer.token, sizeof(peer.token));
    if (different)
        close_peer();
    else {
        peer.used = 0;
        peer.phase = ACK;
    }
}

/* Purpose: Receive up to the first LF and run at most one complete frame.
 * Args: now is monotonic milliseconds. Rets: void.
 * Notes: Leave subsequent frames in the socket until the reply is sent.
 */
static void receive_frame(int64_t now)
{
    char *next = peer.frame + peer.used;
    ssize_t got = recv(peer.fd, next, sizeof(peer.frame) - peer.used, MSG_PEEK);
    if (!progressed(got))
        return;
    char *lf = memchr(next, '\n', (size_t)got);
    size_t read_size = lf ? (size_t)(lf - next) + 1 : (size_t)got;
    got = recv(peer.fd, next, read_size, 0);
    if (!progressed(got))
        return;
    if (!peer.used)
        peer.io_due = now + STEP_MS;
    peer.used += (size_t)got;
    if (peer.frame[peer.used - 1] != '\n') {
        if (peer.used == sizeof(peer.frame))
            close_peer();
        return;
    }
    host_mcp_status status =
        host_mcp_handle(&peer.session, workspace, peer.frame, peer.used - 1,
                        &peer.reply);
    peer.used = 0;
    if (status != HOST_MCP_REPLY && status != HOST_MCP_SILENT) {
        close_peer();
        return;
    }
    now = now_ms();
    if (now < 0 || (peer.handshake_due && now >= peer.handshake_due)) {
        close_peer();
        return;
    }
    if (peer.session.phase == MCP_READY)
        peer.handshake_due = 0;
    peer.io_due = status == HOST_MCP_REPLY ? now + STEP_MS : 0;
}

/* Purpose: Send the private ACK or advance the single pending reply.
 * Args: now is monotonic milliseconds. Rets: void.
 */
static void send_pending(int64_t now)
{
    if (peer.phase == ACK) {
        const unsigned char ack = 1;
        if (progressed(send(peer.fd, &ack, 1, MSG_NOSIGNAL))) {
            peer.phase = FRAMES;
            peer.handshake_due = now + STEP_MS;
        }
        return;
    }
    ssize_t sent = send(peer.fd, peer.reply.data + peer.sent,
                        peer.reply.size - peer.sent, MSG_NOSIGNAL);
    if (!progressed(sent))
        return;
    peer.sent += (size_t)sent;
    if (peer.sent == peer.reply.size) {
        free(peer.reply.data);
        peer.reply = (host_mcp_reply){0};
        peer.sent = 0;
        peer.io_due = 0;
    }
}

/* Purpose: Select the earliest active peer deadline.
 * Args: none. Rets: Monotonic milliseconds, or 0 for no deadline.
 */
static int64_t deadline(void)
{
    if (peer.io_due &&
        (!peer.handshake_due || peer.io_due < peer.handshake_due))
        return peer.io_due;
    return peer.handshake_due;
}

/* Purpose: Serve MCP while the shell waits for its next input byte.
 * Args: none. Rets: 0 for stdin ready or service off, -1 on poll error.
 * Notes: Never read stdin here. No MCP work runs in a foreground command.
 */
int host_mcp_wait(void)
{
    while (listener >= 0) {
        int64_t now = now_ms();
        int64_t due = deadline();
        if (now < 0)
            break;
        if (due && now >= due) {
            close_peer();
            due = 0;
        }
        short interest =
            peer.phase == ACK || peer.reply.data ? POLLOUT : POLLIN;
        struct pollfd fds[] = {{STDIN_FILENO, POLLIN, 0},
                               {listener, POLLIN, 0},
                               {peer.fd, interest, 0}};
        int result = poll(fds, 3, due ? (int)(due - now) : -1);
        if (result < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        now = now_ms();
        if (now < 0 || (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)))
            break;
        short events = fds[2].revents;
        if ((due && now >= due) || (events & (POLLERR | POLLNVAL)))
            close_peer();
        else if (events & (interest | POLLHUP)) {
            if (interest == POLLOUT)
                send_pending(now);
            else if (peer.phase == TOKEN)
                receive_token();
            else
                receive_frame(now);
        }
        if (fds[1].revents & POLLIN)
            accept_peer(now);
        if (fds[0].revents)
            return 0;
    }
    if (listener >= 0) {
        fputs("aishell: MCP service stopped after an I/O failure\n", stderr);
        host_mcp_stop();
    }
    return 0;
}

/* Purpose: Dispatch a local MCP control.
 * Args: argc and argv describe the parsed control.
 * Rets: -1 if not an MCP control; otherwise shell status.
 */
int host_mcp_control(int argc, char **argv)
{
    if (strcmp(argv[0], ":mcp"))
        return -1;
    if (argc == 2 && !strcmp(argv[1], "status"))
        return puts(listener >= 0 ? "mcp: on" : "mcp: off") == EOF ||
               fflush(stdout) == EOF;
    if (argc == 2 && !strcmp(argv[1], "stop"))
        return host_mcp_stop();
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "start"))
        return start(argv[2], argc == 4 ? argv[3] : NULL);
    fputs("aishell: use :mcp start RUN_DIR [WORKSPACE], :mcp status, "
          "or :mcp stop\n",
          stderr);
    return 2;
}