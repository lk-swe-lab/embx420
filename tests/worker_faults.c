#define _GNU_SOURCE
#include <dirent.h>   /* opendir, readdir, closedir. */
#include <errno.h>    /* errno, EMFILE, EAGAIN, ENOMEM, EIO. */
#include <fcntl.h>    /* AT_SYMLINK_NOFOLLOW. */
#include <pthread.h>  /* pthread_create, pthread_join types. */
#include <signal.h>   /* raise, SIGINT, SIGQUIT. */
#include <spawn.h>    /* posix_spawn types. */
#include <stdio.h>    /* fprintf, stderr. */
#include <stdlib.h>   /* getenv. */
#include <string.h>   /* strcmp. */
#include <sys/stat.h> /* struct stat, S_ISSOCK. */
#include <sys/wait.h> /* waitpid. */

int __real_pipe2(int fd[2], int flags);
int __real_pthread_create(pthread_t *, const pthread_attr_t *,
                          void *(*)(void *), void *);
int __real_pthread_join(pthread_t, void **);
int __real_posix_spawn(pid_t *, const char *,
                       const posix_spawn_file_actions_t *,
                       const posix_spawnattr_t *, char *const[], char *const[]);
pid_t __real_waitpid(pid_t, int *, int);
void *__real_realloc(void *, size_t);
int __real_listen(int, int);
int __wrap_listen(int, int);
int __real_fstatat(int, const char *, struct stat *, int);
int __wrap_fstatat(int, const char *, struct stat *, int);
int __wrap_pipe2(int fd[2], int flags);
int __wrap_pthread_create(pthread_t *, const pthread_attr_t *,
                          void *(*)(void *), void *);
int __wrap_pthread_join(pthread_t, void **);
int __wrap_posix_spawn(pid_t *, const char *,
                       const posix_spawn_file_actions_t *,
                       const posix_spawnattr_t *, char *const[], char *const[]);
pid_t __wrap_waitpid(pid_t, int *, int);
void *__wrap_realloc(void *, size_t);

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

/* Purpose: Fail the first no-follow observation of a bound MCP socket.
 * Args: fstatat arguments. Rets: real result or EIO.
 */
int __wrap_fstatat(int dir, const char *path, struct stat *st, int flags)
{
    static int failed;
    int status = __real_fstatat(dir, path, st, flags);
    if (!status && !failed && flags == AT_SYMLINK_NOFOLLOW &&
        !strcmp(path, "mcp.sock") && S_ISSOCK(st->st_mode) &&
        mode_is("mcp-bound-stat")) {
        failed = 1;
        errno = EIO;
        return -1;
    }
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
    if (initial_fds >= 0)
        fprintf(stderr,
                "AUDIT fds=%d threads=%d joins=%d children=%d reaps=%d\n",
                fd_count() - initial_fds, threads, joined, children, reaped);
}
