/* Summary: Run the private local MCP socket.
 * Purpose: Authenticate clients and exchange MCP messages in the shell loop.
 */

#define _GNU_SOURCE
#include "host_mcp_transport.h" /* Local service API. */
#include "linux_portability.h" /* Nonblocking log and credential wipe. */
#include "host_execute.h"       /* host_try_stderr_notice. */
#include "host_mcp.h"           /* Accepted frame handler and limits. */
#include "pkg_fs.h"             /* pkg_dir_open, pkg_child_dir, dirs. */
#include <errno.h>              /* errno, EINTR, ENOENT. */
#include <fcntl.h>              /* openat, fcntl, O_*, AT_*. */
#include <limits.h>             /* PATH_MAX. */
#include <poll.h>               /* poll, pollfd, POLL*. */
#include <stdint.h>             /* int64_t. */
#include <stdlib.h>             /* free, getenv, mkdtemp. */
#include <stdio.h>              /* puts, fflush, snprintf, stdio streams. */
#include <string.h>             /* strcmp, memcpy, explicit_bzero. */
#include <sys/random.h>         /* getrandom, GRND_NONBLOCK. */
#include <sys/socket.h>         /* socket, bind, listen, SOCK_*, AF_UNIX. */
#include <sys/stat.h>           /* fstat, fstatat, lstat, fchmod, umask. */
#include <sys/uio.h>            /* iovec, pwritev2, RWF_NOWAIT. */
#include <sys/un.h>             /* sockaddr_un. */
#include <time.h>               /* clock_gettime, CLOCK_MONOTONIC. */
#include <unistd.h>             /* close, read, isatty, STDERR_FILENO, etc. */

#define SOCKET_NAME "mcp.sock"
#define RELAY_KEY "relay.token"
#define AUTO_LEAF "am-XXXXXX"
#define TOKEN_SIZE 32u
#define STEP_MS_MAX 3000

static int step_ms = STEP_MS_MAX;
static int service_started;

static int directory = -1, workspace = -1, listener = -1, bound;
static int fs_writes;

/* Purpose: Take a read-only discovery snapshot for local proposals.
 * Args: reply starts empty and owns the snapshot on success.
 * Rets: 0 on success, -1 on error.
 */
int host_mcp_local_catalog(host_mcp_reply *reply)
{
    return host_mcp_catalog_policy(workspace, fs_writes, reply);
}

/* Purpose: Use ordinary tool handlers with the current workspace policy.
 * Args: proposal and confirm are borrowed; reply receives owned bytes.
 * Rets: See host_mcp_proposal.
 */
int host_mcp_local_proposal(const char *proposal,
                            int (*confirm)(const char *, const char *),
                            host_mcp_reply *reply)
{
    return host_mcp_proposal_policy(proposal, confirm, workspace, fs_writes,
                                    reply);
}
static int package_admin;
static host_upload_policy upload_policy = {.directory = -1};
static int auto_parent = -1, auto_token = -1, auto_dir_known;
static char auto_leaf[sizeof(AUTO_LEAF)];
static struct stat bound_socket, auto_dir_stat;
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

/* Purpose: Write a fixed operational event to the shell's diagnostics.
 * Args: event is an internal literal, never request or credential data.
 * Rets: void. Notes: Logging is best effort and does not affect status.
 */
static void log_event(const char *event)
{
    char line[96];
    int len = snprintf(line, sizeof(line), "aishell: MCP %s\n", event);
    if (len < 0 || (size_t)len >= sizeof(line))
        return;
    int flags = fcntl(STDERR_FILENO, F_GETFL);
    if (flags < 0 || (flags & O_PATH) || (flags & O_ACCMODE) == O_RDONLY)
        return;
    struct stat info;
    if (fstat(STDERR_FILENO, &info))
        return;
    if (S_ISSOCK(info.st_mode)) {
        (void)send(STDERR_FILENO, line, (size_t)len,
                   MSG_DONTWAIT | MSG_NOSIGNAL);
    } else if (S_ISREG(info.st_mode)) {
        struct iovec record = {line, (size_t)len};
        (void)aishell_log_nowait(STDERR_FILENO, &record);
    } else if (S_ISFIFO(info.st_mode))
        host_try_stderr_notice(line, (size_t)len, 1);
    else if (S_ISCHR(info.st_mode) && isatty(STDERR_FILENO))
        host_try_stderr_notice(line, (size_t)len, 0);
}

/* Purpose: Release the peer and all per-session data.
 * Args: event is a fixed diagnostic for closing an open peer. Rets: void.
 */
static void close_peer(const char *event)
{
    int active = peer.fd >= 0;
    if (active)
        close(peer.fd);
    if (host_upload_clear(&peer.session.upload))
        fputs("aishell: cannot clean MCP upload stage\n", stderr);
    free(peer.reply.data);
    explicit_bzero(&peer, sizeof(peer));
    peer.fd = -1;
    if (active)
        log_event(event);
}

/* Purpose: Check that two observations name the same inode.
 * Args: a and b borrow stat data. Rets: true if the identities match.
 */
static int same_inode(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

/* Purpose: Remove only a matching entry from a pinned parent.
 * Args: dir and leaf select the entry; owned is its identity; flags are
 *       unlinkat flags.
 * Rets: 0 on removal or absence; 1 on replacement or error.
 */
static int remove_owned(int dir, const char *leaf, const struct stat *owned,
                        int flags)
{
    struct stat current;
    if (fstatat(dir, leaf, &current, AT_SYMLINK_NOFOLLOW))
        return errno != ENOENT;
    return !same_inode(owned, &current) || unlinkat(dir, leaf, flags) != 0;
}

/* Purpose: Remove the private files and directory created at startup.
 * Args: none. Rets: 0 on success; 1 on cleanup failure.
 */
static int remove_auto_dir(void)
{
    int status = 0;
    if (auto_token >= 0) {
        struct stat pinned;
        status = fstat(auto_token, &pinned) != 0 ||
                 remove_owned(directory, RELAY_KEY, &pinned, 0);
        close(auto_token);
        auto_token = -1;
    }
    struct stat pinned;
    status |= !auto_dir_known || directory < 0 || fstat(directory, &pinned) ||
              !same_inode(&auto_dir_stat, &pinned) ||
              remove_owned(auto_parent, auto_leaf, &auto_dir_stat,
                           AT_REMOVEDIR);
    close(auto_parent);
    auto_parent = -1;
    auto_dir_known = 0;
    return status;
}

/* Purpose: Close the service and remove its owned endpoint files.
 * Args: none. Rets: 0 on success; 1 on cleanup failure.
 */
int host_mcp_stop(void)
{
    int status = 0;
    close_peer("peer closed (service stopping)");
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
    if (auto_parent >= 0)
        status |= remove_auto_dir();
    if (directory >= 0)
        close(directory);
    if (workspace >= 0)
        close(workspace);
    listener = directory = workspace = -1;
    package_admin = 0;
    fs_writes = 0;
    upload_policy = (host_upload_policy){.directory = -1};
    explicit_bzero(server_token, sizeof(server_token));
    if (status)
        fputs("aishell: cannot remove MCP endpoint\n", stderr);
    if (service_started) {
        service_started = 0;
        log_event("service stopped");
    }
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

/* Purpose: Find the directory path used by a local relay.
 * Args: path receives up to size bytes, including the terminator.
 * Rets: Path length, or -1 if unavailable or too long.
 */
static ssize_t run_path(char *path, size_t size)
{
    char proc[48];
    int n = snprintf(proc, sizeof(proc), "/proc/self/fd/%d", directory);
    if (n < 0 || (size_t)n >= sizeof(proc))
        return -1;
    ssize_t length = readlink(proc, path, size);
    if (length < 0 || (size_t)length >= size)
        return -1;
    path[length] = '\0';
    return length;
}

/* Purpose: Check room for a temporary FD before making a filesystem entry.
 * Args: fd is a live, borrowed descriptor. Rets: 0 or -1.
 * Notes: Called on the main thread before workers can open descriptors.
 */
static int check_fd_room(int fd)
{
    int spare = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    return spare < 0 ? -1 : close(spare);
}

/* Purpose: Record the socket identity before checking its named entry.
 * Args: none. Rets: void. On success, stop owns the matching leaf.
 */
static void remember_auto_socket(void)
{
    int fd = openat(directory, SOCKET_NAME, O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return;
    bound = !fstat(fd, &bound_socket) && S_ISSOCK(bound_socket.st_mode) &&
            bound_socket.st_uid == geteuid();
    close(fd);
}

/* Purpose: Bind the fixed leaf relative to the verified directory.
 * Args: none. Rets: 0 or -1; caller cleans up on failure.
 * Notes: Linux has no bindat. Use procfs to anchor pathname resolution.
 * Umask changes only around bind, while there are no command workers.
 */
static int bind_listener(void)
{
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    char physical[sizeof(address.sun_path)];
    if (auto_parent < 0) {
        ssize_t len = run_path(physical, sizeof(physical));
        if (len < 0 || (size_t)len + sizeof("/" SOCKET_NAME) > sizeof(physical))
            return -1;
    }
    int n = snprintf(address.sun_path, sizeof(address.sun_path),
                     "/proc/self/fd/%d/%s", directory, SOCKET_NAME);
    if (n < 0 || (size_t)n >= sizeof(address.sun_path))
        return -1;
    listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0)
        return -1;
    if (auto_parent >= 0 && check_fd_room(listener))
        return -1;
    mode_t mask = umask(0177);
    int status = bind(listener, (struct sockaddr *)&address, sizeof(address));
    umask(mask);
    if (status)
        return -1;
    /* bind just created this leaf in the owner's private directory.
     * The listener pins the inode until after stop checks its identity. */
    if (auto_parent >= 0)
        remember_auto_socket();
    struct stat current;
    if (fstatat(directory, SOCKET_NAME, &current, AT_SYMLINK_NOFOLLOW)) {
        if (!bound && errno != ENOENT)
            fputs("aishell: cannot confirm MCP socket cleanup\n", stderr);
        return -1;
    }
    if (!S_ISSOCK(current.st_mode) || current.st_uid != geteuid() ||
        (bound && !same_inode(&bound_socket, &current)))
        return -1;
    bound_socket = current;
    bound = 1;
    return (bound_socket.st_mode & 07777) == 0600 ? listen(listener, 1) : -1;
}

/* Purpose: Enable MCP with a private run directory and optional workspace.
 * Args: path selects the run directory; work_path selects the workspace or
 *       is NULL. Both are borrowed local paths. admin enables package writes
 *       for peers that pass admission on this listener.
 * Rets: shell status.
 */
/* Purpose: Check the explicit write root before granting endpoint permission.
 * Args: fd is a pinned directory. Rets: 1 owned 0700 directory, else 0.
 */
static int write_workspace_ready(int fd)
{
    struct stat info;
    return fd >= 0 && fstat(fd, &info) == 0 && S_ISDIR(info.st_mode) &&
           info.st_uid == geteuid() && (info.st_mode & 0777) == 0700;
}

static int start(const char *path, const char *work_path, int admin, int writes)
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
        !bind_listener()) {
        if (writes && !write_workspace_ready(workspace)) {
            host_mcp_stop();
            fputs("aishell: writes need an explicit owned 0700 workspace\n",
                  stderr);
            return 1;
        }
        package_admin = admin;
        fs_writes = writes;
        if (admin)
            (void)host_upload_policy_read(&upload_policy, directory);
        service_started = 1;
        log_event("service started");
        return 0;
    }
    host_mcp_stop();
    fputs("aishell: cannot start MCP service\n", stderr);
    return 1;
}

/* Purpose: Create a new private directory below an anchored parent.
 * Args: parent borrows an allowed directory descriptor.
 * Rets: 0 or -1. On creation, stop owns the directory and parent FD.
 */
static int create_auto_dir(int parent)
{
    if (check_fd_room(parent))
        return -1;
    char path[64];
    int n = snprintf(path, sizeof(path), "/proc/self/fd/%d/%s", parent,
                     AUTO_LEAF);
    if (n < 0 || (size_t)n >= sizeof(path))
        return -1;
    mode_t mask = umask(0077);
    char *created = mkdtemp(path);
    umask(mask);
    if (!created)
        return -1;
    auto_parent = parent;
    memcpy(auto_leaf, path + n - (sizeof(auto_leaf) - 1), sizeof(auto_leaf));
    if (fstatat(parent, auto_leaf, &auto_dir_stat, AT_SYMLINK_NOFOLLOW) ||
        !S_ISDIR(auto_dir_stat.st_mode) || auto_dir_stat.st_uid != geteuid())
        return -1;
    auto_dir_known = 1;
    directory = pkg_child_dir(auto_parent, auto_leaf, 0, 1);
    if (directory < 0) {
        /* Pin the entry for cleanup even if an ACL denies an ordinary open.
         * Stop checks it against the recorded identity before removal. */
        directory = openat(parent, auto_leaf,
                           O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        return -1;
    }
    struct stat pinned;
    if (fstat(directory, &pinned) || !same_inode(&auto_dir_stat, &pinned))
        return -1;
    return fchmod(directory, 0700);
}

/* Purpose: Check that the relay can resolve the published directory path.
 * Args: none. Rets: 0 if the physical path resolves to this run directory.
 */
static int check_auto_path(void)
{
    char path[PATH_MAX];
    struct stat current;
    return run_path(path, sizeof(path)) < 0 || lstat(path, &current) ||
           !same_inode(&auto_dir_stat, &current) ? -1 : 0;
}

/* Purpose: Create and retain the identity of the private relay credential.
 * Args: none. Rets: 0 or -1. Stop owns the file after exclusive creation.
 */
static int create_auto_token(void)
{
    if (getrandom(server_token, TOKEN_SIZE, GRND_NONBLOCK) != TOKEN_SIZE)
        return -1;
    auto_token = openat(directory, RELAY_KEY,
                        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                        0600);
    if (auto_token < 0 || fchmod(auto_token, 0600))
        return -1;
    size_t used = 0;
    while (used < TOKEN_SIZE) {
        ssize_t n = write(auto_token, server_token + used, TOKEN_SIZE - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        used += (size_t)n;
    }
    return 0;
}

/* Purpose: Start the default private service with a fresh relay credential.
 * Args: none. Rets: void. Report failure but preserve the command loop.
 */
void host_mcp_start_default(void)
{
    uid_t owner = geteuid();
    if (!owner || listener >= 0)
        return;
    const char *path = getenv("TMPDIR");
    if (!path || !*path)
        path = getenv("HOME");
    int parent = path && *path == '/' ? pkg_dir_open(path) : -1;
    struct stat st;
    if (parent >= 0 && !fstat(parent, &st) &&
        (st.st_uid == owner || st.st_uid == 0) &&
        (!(st.st_mode & 0022) || (st.st_mode & S_ISVTX)) &&
        !create_auto_dir(parent) && !check_auto_path() &&
        !create_auto_token() && !bind_listener()) {
        service_started = 1;
        log_event("service started");
        return;
    }
    if (parent >= 0 && auto_parent < 0)
        close(parent);
    host_mcp_stop();
    fputs("aishell: cannot start MCP service\n", stderr);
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
    peer.handshake_due = now + step_ms;
}

/* Purpose: Close on EOF or a permanent socket error.
 * Args: count is the most recent socket result. Rets: 1 for progress.
 */
static int progressed(ssize_t count)
{
    if (count > 0)
        return 1;
    if (count == 0)
        close_peer("peer closed (EOF)");
    else if (errno != EINTR && errno != EAGAIN)
        close_peer("peer closed (I/O error)");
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
        close_peer("peer closed (admission rejected)");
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
        peer.io_due = now + step_ms;
    peer.used += (size_t)got;
    if (peer.frame[peer.used - 1] != '\n') {
        if (peer.used == sizeof(peer.frame))
            close_peer("peer closed (frame too large)");
        return;
    }
    host_mcp_status status =
        host_mcp_handle(&peer.session, workspace, peer.frame, peer.used - 1,
                        &peer.reply);
    peer.used = 0;
    if (status != HOST_MCP_REPLY && status != HOST_MCP_SILENT) {
        close_peer("peer closed (frame handling failed)");
        return;
    }
    now = now_ms();
    if (now < 0) {
        close_peer("peer closed (clock error)");
        return;
    }
    if (peer.handshake_due && now >= peer.handshake_due) {
        close_peer("peer closed (timeout)");
        return;
    }
    if (peer.handshake_due && peer.session.phase == MCP_READY) {
        peer.handshake_due = 0;
        log_event("session ready");
    }
    peer.io_due = status == HOST_MCP_REPLY ? now + step_ms : 0;
}

/* Purpose: Send the private ACK or advance the single pending reply.
 * Args: now is monotonic milliseconds. Rets: void.
 */
static void send_pending(int64_t now)
{
    if (peer.phase == ACK) {
        const unsigned char ack = 1;
        if (progressed(send(peer.fd, &ack, 1, MSG_NOSIGNAL))) {
            peer.session.package_admin = package_admin;
            peer.session.fs_writes = fs_writes;
            if (upload_policy.directory >= 0)
                peer.session.upload_policy = &upload_policy;
            peer.phase = FRAMES;
            peer.handshake_due = now + step_ms;
            log_event("peer admitted");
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

/* Purpose: Discard an expired upload without closing the MCP connection.
 * Args: now is monotonic milliseconds. Rets: Next deadline or zero.
 */
static int64_t expire_upload(int64_t now)
{
    int64_t due = host_upload_deadline(peer.session.upload);
    if (due && now >= due) {
        if (host_upload_clear(&peer.session.upload))
            fputs("aishell: cannot clean MCP upload stage\n", stderr);
        due = 0;
    }
    return due;
}

static int (*input_tick)(void);

/* Purpose: Install a local maintenance check for the input wait.
 * Args: tick collects ready work and returns 1 while work remains.
 * Rets: void. Notes: The check must not block or use stdin.
 */
void host_mcp_input_tick(int (*tick)(void)) { input_tick = tick; }

/* Purpose: Serve MCP while the shell waits for its next input byte.
 * Args: none. Rets: 0 for stdin ready or nothing to service, -1 on error.
 * Notes: Never read stdin here. No MCP work runs in a foreground command.
 */
int host_mcp_wait(void)
{
    enum { INPUT_TICK_MS = 100 };
    for (;;) {
        int pending = input_tick && input_tick();
        if (listener < 0) {
            if (!pending)
                return 0;
            struct pollfd input = {STDIN_FILENO, POLLIN, 0};
            int result = poll(&input, 1, INPUT_TICK_MS);
            if (result > 0)
                return 0;
            if (result < 0 && errno != EINTR)
                return -1;
            continue;
        }
        int64_t now = now_ms();
        int64_t due = deadline();
        if (now < 0)
            goto service_error;
        if (due && now >= due) {
            close_peer("peer closed (timeout)");
            due = 0;
        }
        int64_t wake = expire_upload(now);
        if (due && (!wake || due < wake))
            wake = due;
        short interest =
            peer.phase == ACK || peer.reply.data ? POLLOUT : POLLIN;
        struct pollfd fds[] = {{STDIN_FILENO, POLLIN, 0},
                               {listener, POLLIN, 0},
                               {peer.fd, interest, 0}};
        int timeout = wake ? (int)(wake - now) : -1;
        if (pending && (timeout < 0 || timeout > INPUT_TICK_MS))
            timeout = INPUT_TICK_MS;
        int result = poll(fds, 3, timeout);
        if (result < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        now = now_ms();
        if (now < 0 || (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)))
            goto service_error;
        (void)expire_upload(now);
        short events = fds[2].revents;
        if (due && now >= due)
            close_peer("peer closed (timeout)");
        else if (events & (POLLERR | POLLNVAL))
            close_peer("peer closed (I/O error)");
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
        continue;
service_error:
        fputs("aishell: MCP service stopped after an I/O failure\n", stderr);
        host_mcp_stop();
    }
}

/* Purpose: Display or change the per-step transport timeout.
 * Args: value is NULL to display, or a decimal timeout in milliseconds.
 * Rets: Shell status (0 success, 1 operation failed, 2 invalid value).
 */
static int configure_timeout(const char *value)
{
    if (!value)
        return printf("mcp: timeout %d ms\n", step_ms) < 0 ||
               fflush(stdout) == EOF;
    int ms = 0;
    for (const char *digit = value; *digit; ++digit) {
        if (*digit < '0' || *digit > '9')
            goto invalid;
        ms = ms * 10 + (*digit - '0');
        if (ms > STEP_MS_MAX)
            goto invalid;
    }
    if (!ms)
        goto invalid;
    if (listener >= 0) {
        fputs("aishell: stop MCP before changing its timeout\n", stderr);
        return 1;
    }
    step_ms = ms;
    return 0;
invalid:
    fprintf(stderr, "aishell: MCP timeout must be 1 to %d ms\n", STEP_MS_MAX);
    return 2;
}

/* Purpose: Dispatch a local MCP control.
 * Args: argc and argv describe the parsed control.
 * Rets: -1 if not an MCP control; otherwise shell status.
 */
int host_mcp_control(int argc, char **argv)
{
    if (strcmp(argv[0], "mcp"))
        return -1;
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "timeout"))
        return configure_timeout(argc == 3 ? argv[2] : NULL);
    if (argc == 2 && !strcmp(argv[1], "status"))
        return puts(listener < 0 ? "mcp: off" :
                    package_admin ? "mcp: on (package admin)" :
                    fs_writes ? "mcp: on (workspace files)" :
                                "mcp: on") == EOF ||
               fflush(stdout) == EOF;
    if (argc == 2 && !strcmp(argv[1], "endpoint")) {
        char path[PATH_MAX];
        if (listener < 0 || run_path(path, sizeof(path)) < 0) {
            fputs("aishell: no MCP endpoint\n", stderr);
            return 1;
        }
        return puts(path) == EOF || fflush(stdout) == EOF;
    }
    if (argc == 2 && !strcmp(argv[1], "stop"))
        return host_mcp_stop();
    if (argc == 3 || argc == 4) {
        int admin = !strcmp(argv[1], "start-admin");
        int writes = !strcmp(argv[1], "start-files");
        if (writes && argc != 4)
            return 2;
        if (admin || writes || !strcmp(argv[1], "start"))
            return start(argv[2], argc == 4 ? argv[3] : NULL, admin, writes);
    }
    fputs("aishell: use mcp start|start-admin RUN_DIR [WORKSPACE], "
          "mcp start-files RUN_DIR WORKSPACE, mcp status, mcp endpoint, "
          "mcp stop, or mcp timeout [MS]\n",
          stderr);
    return 2;
}