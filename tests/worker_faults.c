#define _GNU_SOURCE
#include <dirent.h>   /* opendir, readdir, closedir. */
#include <errno.h>    /* errno, EMFILE, EAGAIN, ENOMEM, EIO. */
#include <fcntl.h>    /* fcntl, O_*, F_GETFL, AT_SYMLINK_NOFOLLOW. */
#include <poll.h>     /* poll, pollfd, POLL*. */
#include <pthread.h>  /* pthread_create, pthread_join types. */
#include <signal.h>   /* raise, SIGINT, SIGQUIT. */
#include <spawn.h>    /* posix_spawn types. */
#include <stdarg.h>   /* va_list, va_start, va_arg, va_end. */
#include <stdio.h>    /* fprintf, vfprintf, stderr. */
#include <stdlib.h>   /* atoi, exit, getenv. */
#include <string.h>   /* strcmp, strstr, memcmp, memmem. */
#include <sys/stat.h> /* mode_t, struct stat, S_ISSOCK, S_ISDIR. */
#include <sys/wait.h> /* waitpid. */
#include <unistd.h>   /* write, close, fork. */

int __real_pipe2(int fd[2], int flags);
int __real_pthread_create(pthread_t *, const pthread_attr_t *,
                          void *(*)(void *), void *);
int __real_pthread_join(pthread_t, void **);
int __real_posix_spawn(pid_t *, const char *,
                       const posix_spawn_file_actions_t *,
                       const posix_spawnattr_t *, char *const[], char *const[]);
pid_t __real_waitpid(pid_t, int *, int);
int __real_host_mcp_wait(void);
int __wrap_host_mcp_wait(void);
void *__real_realloc(void *, size_t);
int __real_listen(int, int);
int __wrap_listen(int, int);
int __real_fstatat(int, const char *, struct stat *, int);
int __wrap_fstatat(int, const char *, struct stat *, int);
int __real_openat(int, const char *, int, ...);
int __wrap_openat(int, const char *, int, ...);
int __real_fstat(int, struct stat *);
int __wrap_fstat(int, struct stat *);
int __wrap_pipe2(int fd[2], int flags);
int __wrap_pthread_create(pthread_t *, const pthread_attr_t *,
                          void *(*)(void *), void *);
int __wrap_pthread_join(pthread_t, void **);
int __wrap_posix_spawn(pid_t *, const char *,
                       const posix_spawn_file_actions_t *,
                       const posix_spawnattr_t *, char *const[], char *const[]);
pid_t __wrap_waitpid(pid_t, int *, int);
void *__wrap_realloc(void *, size_t);

ssize_t __real_write(int, const void *, size_t);
ssize_t __wrap_write(int, const void *, size_t);
int __real_renameat2(int, const char *, int, const char *, unsigned int);
int __wrap_renameat2(int, const char *, int, const char *, unsigned int);
int __real_close(int);
int __wrap_close(int);
int __wrap_fprintf(FILE *, const char *, ...);

static int close_after_publish;
static int stage_pin = -1;
static int pipes, threads, children, joined, reaped;
static int thread_attempts, spawn_attempts, initial_fds = -1;

/* Purpose: Count live descriptors without retaining the directory stream.
 * Args: none. Rets: count or -1.
 */
static int fd_count(void)
{
    DIR *dir = opendir("/proc/self/fd");
    if (!dir)
        return -1;
    int count = 0;
    while (readdir(dir))
        ++count;
    closedir(dir);
    return count;
}

/* Purpose: Select only a test-linked injection mode.
 * Args: mode is an exact fixture name. Rets: boolean.
 */
static int mode_is(const char *mode)
{
    const char *value = getenv("AISHELL_FAULT");
    return value && !strcmp(value, mode);
}

/* Purpose: Exercise normal exit from inside the active command loop.
 * Args: none. Rets: The real wait result unless the test requests exit.
 */
int __wrap_host_mcp_wait(void)
{
    static int checked_child;
    int result = __real_host_mcp_wait();
    if (result >= 0 && mode_is("mcp-process-exit"))
        exit(42);
    if (result >= 0 && !checked_child && mode_is("mcp-child-exit")) {
        checked_child = 1;
        pid_t child = fork();
        if (child == 0)
            exit(44);
        int status;
        pid_t collected;
        if (child < 0)
            exit(43);
        do {
            collected = __real_waitpid(child, &status, 0);
        } while (collected < 0 && errno == EINTR);
        if (collected != child || !WIFEXITED(status) || WEXITSTATUS(status) != 44)
            exit(43);
    }
    return result;
}

/* Purpose: Fail the first stage pin open or mark it for a stat fault.
 * Args: openat arguments. Rets: Real result or EIO.
 */
int __wrap_openat(int dir, const char *path, int flags, ...)
{
    static int seen;
    if (flags & O_CREAT || (flags & O_TMPFILE) == O_TMPFILE) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = va_arg(ap, mode_t);
        va_end(ap);
        return __real_openat(dir, path, flags, mode);
    }
    if (!seen && (flags & O_PATH) && !strcmp(path, ".mcp-upload")) {
        seen = 1;
        if (mode_is("mcp-upload-pin-open") ||
            mode_is("mcp-upload-no-identity")) {
            errno = EIO;
            return -1;
        }
        if (mode_is("mcp-upload-pin-stat")) {
            stage_pin = __real_openat(dir, path, flags);
            return stage_pin;
        }
    }
    return __real_openat(dir, path, flags);
}

/* Purpose: Fail the first stat on the real stage pin without filling st.
 * Args: fstat arguments. Rets: Real result or EIO.
 */
int __wrap_fstat(int fd, struct stat *st)
{
    if (fd >= 0 && fd == stage_pin) {
        stage_pin = -1;
        errno = EIO;
        return -1;
    }
    return __real_fstat(fd, st);
}

/* Purpose: Flag a completion that takes the blocking stdio path.
 * Args: stream and format begin a normal fprintf call. Rets: count or -1.
 */
int __wrap_fprintf(FILE *stream, const char *format, ...)
{
    if (stream == stderr && mode_is("background-notice-eagain") &&
        strstr(format, "] done (")) {
        static const char marker[] = "completion used stdio\n";
        (void)__real_write(STDOUT_FILENO, marker, sizeof(marker) - 1);
        errno = EAGAIN;
        return -1;
    }
    va_list ap;
    va_start(ap, format);
    int result = vfprintf(stream, format, ap);
    va_end(ap);
    return result;
}

/* Purpose: Observe or inject upload and diagnostic write failures.
 * Args: fd, data and size are the write arguments.
 * Rets: Real result or -1 with ENOSPC or EAGAIN.
 */
ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    const char *mcp_reader = getenv("AISHELL_MCP_LOG_READER");
    static const char started[] = "aishell: MCP service started\n";
    if (mcp_reader && size == sizeof(started) - 1 &&
        !memcmp(data, started, sizeof(started) - 1)) {
        (void)__real_close(atoi(mcp_reader));
        /* An unrelated write must see the last reader go away. Poll instead
         * of writing on stderr from this probe and raising another SIGPIPE. */
        struct pollfd inherited = {.fd = STDERR_FILENO, .events = POLLOUT};
        int no_reader = poll(&inherited, 1, 0) == 1 &&
                        (inherited.revents & POLLERR);
        static const char gone[] = "stderr has no reader\n";
        static const char pinned[] = "stderr reader is pinned\n";
        if (no_reader)
            (void)__real_write(STDOUT_FILENO, gone, sizeof(gone) - 1);
        else
            (void)__real_write(STDOUT_FILENO, pinned, sizeof(pinned) - 1);
    }
    static const char prefix[] = "aishell: [";
    const char *reader = getenv("AISHELL_NOTICE_READER");
    if (reader && size >= sizeof(prefix) - 1 &&
        !memcmp(data, prefix, sizeof(prefix) - 1) &&
        memmem(data, size, "] done (", sizeof("] done (") - 1)) {
        (void)__real_close(atoi(reader));
        ssize_t result = __real_write(fd, data, size);
        int error = errno;
        static const char epipe[] = "completion hit EPIPE\n";
        static const char wrote[] = "completion did not get EPIPE\n";
        if (result < 0 && error == EPIPE)
            (void)__real_write(STDOUT_FILENO, epipe, sizeof(epipe) - 1);
        else
            (void)__real_write(STDOUT_FILENO, wrote, sizeof(wrote) - 1);
        errno = error;
        return result;
    }
    if (mode_is("background-notice-eagain") && size >= sizeof(prefix) - 1 &&
        !memcmp(data, prefix, sizeof(prefix) - 1) &&
        memmem(data, size, "] done (", sizeof("] done (") - 1)) {
        static const char good[] = "completion hit EAGAIN\n";
        static const char bad[] = "completion used unsafe fd\n";
        int flags = fcntl(fd, F_GETFL);
        int inherited = fcntl(STDERR_FILENO, F_GETFL);
        if (fd != STDERR_FILENO && flags >= 0 && (flags & O_NONBLOCK) &&
            (flags & O_ACCMODE) == O_WRONLY &&
            inherited >= 0 && !(inherited & O_NONBLOCK))
            (void)__real_write(STDOUT_FILENO, good, sizeof(good) - 1);
        else
            (void)__real_write(STDOUT_FILENO, bad, sizeof(bad) - 1);
        errno = EAGAIN;
        return -1;
    }
    struct stat st;
    if (mode_is("mcp-upload-enospc") && !fstat(fd, &st) &&
        S_ISREG(st.st_mode)) {
        errno = ENOSPC;
        return -1;
    }
    return __real_write(fd, data, size);
}

/* Purpose: Observe the real successful release publication in the fault test.
 * Args: from, old, to, new and flags are the renameat2 arguments.
 * Rets: Real result.
 */
int __wrap_renameat2(int from, const char *old, int to, const char *new,
                    unsigned int flags)
{
    int result = __real_renameat2(from, old, to, new, flags);
    if (!result && mode_is("mcp-install-postcommit") &&
        !strncmp(new, "hello-", sizeof("hello-") - 1))
        close_after_publish = 1;
    return result;
}

/* Purpose: Inject a late error after closing the published directory.
 * Args: fd is the descriptor to close. Rets: Real result or -1 with EIO.
 */
int __wrap_close(int fd)
{
    int result = __real_close(fd);
    if (close_after_publish) {
        close_after_publish = 0;
        errno = EIO;
        return -1;
    }
    return result;
}

/* Purpose: Inject listen failure after a successful bind.
 * Args: fd and backlog are the listen arguments. Rets: real result or EIO.
 */
int __wrap_listen(int fd, int backlog)
{
    if (mode_is("mcp-listen")) {
        errno = EIO;
        return -1;
    }
    return __real_listen(fd, backlog);
}

/* Purpose: Fail the first named observation of an owned MCP entry.
 * Args: fstatat arguments. Rets: real result or EIO.
 */
int __wrap_fstatat(int dir, const char *path, struct stat *st, int flags)
{
    static int failed;
    struct stat observed;
    int status = __real_fstatat(dir, path, &observed, flags);
    if (!status && !failed && flags == AT_SYMLINK_NOFOLLOW &&
        ((!strcmp(path, "mcp.sock") && S_ISSOCK(observed.st_mode) &&
          mode_is("mcp-bound-stat")) ||
         (!strcmp(path, ".mcp-upload") && S_ISDIR(observed.st_mode) &&
          (mode_is("mcp-upload-stage-stat") ||
           mode_is("mcp-upload-no-identity"))))) {
        failed = 1;
        errno = EIO;
        return -1;
    }
    if (!status)
        *st = observed;
    return status;
}

/* Purpose: Reject buffer growth beyond the line limit plus the terminator.
 * Args: realloc arguments. Rets: real result or ENOMEM.
 */
void *__wrap_realloc(void *ptr, size_t size)
{
    if (size > 65537 && mode_is("line-allocation")) {
        errno = ENOMEM;
        return NULL;
    }
    return __real_realloc(ptr, size);
}

/* Purpose: Inject pipe allocation failure before workers launch.
 * Args: pipe2 arguments. Rets: normal result or EMFILE.
 */
int __wrap_pipe2(int fd[2], int flags)
{
    if (initial_fds < 0)
        initial_fds = fd_count();
    ++pipes;
    if (pipes == 1 && mode_is("wake-signal")) {
        raise(SIGINT);
        errno = EMFILE;
        return -1;
    }
    if (pipes == 2 && mode_is("pipe2")) {
        errno = EMFILE;
        return -1;
    }
    return __real_pipe2(fd, flags);
}

/* Purpose: Inject partial thread launch failure or a construction interrupt.
 * Args: pthread_create arguments. Rets: real result or EAGAIN.
 */
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*run)(void *), void *data)
{
    ++thread_attempts;
    if (thread_attempts == 2 && mode_is("thread2"))
        return EAGAIN;
    if (thread_attempts == 2 && mode_is("thread-signal"))
        raise(SIGINT);
    int error = __real_pthread_create(thread, attr, run, data);
    if (!error)
        ++threads;
    return error;
}

/* Purpose: Count successful exact joins.
 * Args: pthread_join arguments. Rets: real result.
 */
int __wrap_pthread_join(pthread_t thread, void **value)
{
    int error = __real_pthread_join(thread, value);
    if (!error)
        ++joined;
    return error;
}

/* Purpose: Inject partial spawn failure or a construction quit signal.
 * Args: posix_spawn arguments. Rets: real result or ENOMEM.
 */
int __wrap_posix_spawn(pid_t *pid, const char *path,
                       const posix_spawn_file_actions_t *actions,
                       const posix_spawnattr_t *attr, char *const argv[],
                       char *const env[])
{
    ++spawn_attempts;
    if ((spawn_attempts == 2 && mode_is("spawn2")) ||
        (spawn_attempts == 1 && mode_is("spawn1")))
        return ENOMEM;
    if (spawn_attempts == 1 && mode_is("spawn-signal"))
        raise(SIGQUIT);
    int error = __real_posix_spawn(pid, path, actions, attr, argv, env);
    if (!error)
        ++children;
    return error;
}

/* Purpose: Count only successful child collection, not WNOHANG probes.
 * Args: waitpid arguments. Rets: real result.
 */
pid_t __wrap_waitpid(pid_t pid, int *status, int flags)
{
    pid_t got = __real_waitpid(pid, status, flags);
    if (got > 0)
        ++reaped;
    return got;
}

/* Purpose: Report exact cleanup counts from this test-only binary.
 * Args: none. Rets: void.
 */
__attribute__((destructor)) static void audit(void)
{
    /* The pipe-reader fixture intentionally leaves stderr broken. */
    if (initial_fds >= 0 && !getenv("AISHELL_NOTICE_READER"))
        fprintf(stderr,
                "AUDIT fds=%d threads=%d joins=%d children=%d reaps=%d\n",
                fd_count() - initial_fds, threads, joined, children, reaped);
}
