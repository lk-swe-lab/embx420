/* Summary: Run worker threads and external processes, alone or in a pipeline.
 * Purpose: Connect stages with pipes and clean up when they stop.
 */

#define _GNU_SOURCE
#include "host_execute.h"   /* Worker and external execution. */
#include "host_pipeline.h"  /* Complete pipeline plans. */
#include "module_runtime.h" /* Registry lifecycle guard. */
#include <pthread.h>        /* pthread_create, pthread_join, pthread_t. */
#include <stdarg.h>         /* va_list, va_start, va_end. */
#include <stdio.h>          /* snprintf, vsnprintf, fprintf, stderr. */
#include <stdlib.h>         /* abort. */
#include <string.h>         /* strerror. */
#include <spawn.h>          /* posix_spawn, file actions. */
#include <errno.h>          /* errno, EINTR. */
#include <sys/wait.h>       /* waitpid, child status macros. */
#include <unistd.h>         /* pipe2, close, ftruncate, isatty, write. */
#include <fcntl.h> /* open, fcntl, F_GETFL, F_SETFL, F_DUPFD_CLOEXEC, O_*. */
#include <signal.h>         /* Masks, sigtimedwait, kill, signals. */
#include <stdatomic.h>      /* atomic_int, atomic_load, atomic_store. */
#include <time.h>           /* clock_gettime, CLOCK_MONOTONIC, timespec. */
#include <sys/stat.h>       /* fstat, struct stat, file type macros. */
#include <sys/socket.h>     /* send, MSG_DONTWAIT, MSG_NOSIGNAL. */

extern char **environ;

typedef struct {
    const aishell_worker_v1 *worker;
    void *state;
    aishell_stage_v1 io;
    pthread_t thread;
    pid_t pid;
    int started;
    void (*destroy)(void *);
    int status;
    atomic_int done;
} stage;

typedef struct {
    atomic_int reason;
    int wake[2];
    sigset_t signals;
    sigset_t previous;
} cancellation;

/* Purpose: Query sticky cancellation without shared mutable plain data.
 * Args: context borrows the invocation token. Rets: cancellation reason.
 */
static int cancelled(void *context)
{
    cancellation *c = context;
    return atomic_load(&c->reason);
}

/* Purpose: Wake every cooperative I/O waiter once.
 * Args: c is the invocation token; reason is a signal or setup failure 1.
 * Rets: void. Notes: The read end stays open through all joins.
 */
static void cancel(cancellation *c, int reason)
{
    if (!atomic_load(&c->reason)) {
        atomic_store(&c->reason, reason);
        char byte = 'x';
        if (c->wake[1] >= 0)
            (void)write(c->wake[1], &byte, 1);
    }
}

/* Purpose: Consume signals blocked throughout construction and execution.
 * Args: c borrows token and mask. Rets: sticky reason, zero before
 * cancellation.
 */
static int check_signals(cancellation *c)
{
    struct timespec zero = {0};
    int sig;
    while ((sig = sigtimedwait(&c->signals, NULL, &zero)) > 0)
        cancel(c, sig);
    return atomic_load(&c->reason);
}

/* Purpose: Read elapsed monotonic time for bounded child escalation.
 * Args: none. Rets: milliseconds since an arbitrary origin.
 */
static long long milliseconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Purpose: Open a regular file for a stage without opening special files.
 * Args: path is the decoded input file name. Rets: Owned fd or -1.
 * Notes: Inspect and reopen the same object, including through symlinks.
 */
static int open_input(const char *path)
{
    int ref = open(path, O_PATH | O_CLOEXEC);
    if (ref < 0)
        goto error;
    struct stat info;
    if (fstat(ref, &info) != 0) {
        int saved = errno;
        close(ref);
        errno = saved;
        goto error;
    }
    if (!S_ISREG(info.st_mode)) {
        close(ref);
        fprintf(stderr, "aishell: %s: input is not a regular file\n", path);
        return -1;
    }
    char name[40];
    snprintf(name, sizeof(name), "/proc/self/fd/%d", ref);
    int fd = open(name, O_RDONLY | O_CLOEXEC);
    int saved = errno;
    close(ref);
    if (fd >= 0 && fd <= 2) {
        int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        saved = errno;
        close(fd);
        fd = copy;
    }
    if (fd >= 0)
        return fd;
    errno = saved;
error:
    fprintf(stderr, "aishell: %s: %s\n", path, strerror(errno));
    return -1;
}

/* Purpose: Create or truncate a regular file for stage stdout.
 * Args: path is the decoded output file name. Rets: Owned fd or -1.
 * Notes: Pin existing files before opening for I/O. Create exclusively so
 * a new path entry cannot substitute a special file or dangling symlink.
 */
static int open_output(const char *path)
{
    int ref = open(path, O_PATH | O_CLOEXEC);
    int fd;
    if (ref < 0) {
        if (errno != ENOENT)
            goto error;
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    } else {
        struct stat info;
        if (fstat(ref, &info) != 0) {
            int saved = errno;
            close(ref);
            errno = saved;
            goto error;
        }
        if (!S_ISREG(info.st_mode)) {
            close(ref);
            fprintf(stderr, "aishell: %s: output is not a regular file\n",
                    path);
            return -1;
        }
        char name[40];
        snprintf(name, sizeof(name), "/proc/self/fd/%d", ref);
        fd = open(name, O_WRONLY | O_CLOEXEC);
        int saved = errno;
        close(ref);
        errno = saved;
    }
    if (fd < 0)
        goto error;
    if (fd <= 2) {
        int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        int saved = errno;
        close(fd);
        fd = copy;
        errno = saved;
        if (fd < 0)
            goto error;
    }
    if (ref < 0 || ftruncate(fd, 0) == 0)
        return fd;
    int saved = errno;
    close(fd);
    errno = saved;
error:
    fprintf(stderr, "aishell: %s: %s\n", path, strerror(errno));
    return -1;
}

/* Purpose: Give a worker a private nonblocking pipe/device endpoint.
 * Args: fd is borrowed; writing selects access mode. Rets: owned fd or -1.
 * Notes: Do not grant access the borrowed fd does not have. Dup regular files
 * to retain offsets. Reopen standard pipes/devices through procfs for a new
 * open-file description; never change host flags.
 * Sockets cannot be reopened this way and are rejected, not made blocking.
 */
static int worker_endpoint(int fd, int writing)
{
    int borrowed_flags = fcntl(fd, F_GETFL);
    int mode = borrowed_flags & O_ACCMODE;
    int required = writing ? O_WRONLY : O_RDONLY;
    if (borrowed_flags < 0 || (borrowed_flags & O_PATH) ||
        (mode != required && mode != O_RDWR))
        return -1;
    struct stat info;
    if (fstat(fd, &info))
        return -1;
    if (S_ISREG(info.st_mode))
        return fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (fd <= 2) {
        char path[40];
        snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
        return open(path, required | O_CLOEXEC | O_NONBLOCK);
    }
    int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (copy < 0)
        return -1;
    int flags = fcntl(copy, F_GETFL);
    if (flags < 0 || fcntl(copy, F_SETFL, flags | O_NONBLOCK)) {
        close(copy);
        return -1;
    }
    return copy;
}

/* Purpose: Keep worker results in the shell's exit-status range.
 * Args: status is the callback result. Rets: status in 0..255, else 1.
 */
static int worker_status(int status)
{
    return status < 0 || status > 255 ? 1 : status;
}

/* Purpose: Execute only an explicitly worker-safe callback.
 * Args: data borrows stage state until join. Rets: NULL.
 * Notes: Only this worker closes its duplicated stage endpoints.
 */
static void *run_stage(void *data)
{
    stage *s = data;
    s->status = worker_status(s->worker->run(s->state, &s->io));
    close(s->io.input);
    close(s->io.output);
    close(s->io.error);
    atomic_store(&s->done, 1);
    return NULL;
}

/* Purpose: Spawn without PATH search or host descriptor redirection.
 * Args: path/argv/io borrow complete invocation state; pid receives child.
 * Rets: zero launched, nonzero system error.
 */
static int spawn_stage(const char *path, char **argv,
                       const aishell_stage_v1 *io, const sigset_t *mask,
                       pid_t *pid)
{
    posix_spawn_file_actions_t actions;
    int error = posix_spawn_file_actions_init(&actions);
    if (error)
        return error;
    if (!(error = posix_spawn_file_actions_adddup2(&actions, io->input, 0)) &&
        !(error = posix_spawn_file_actions_adddup2(&actions, io->output, 1)))
        error = posix_spawn_file_actions_adddup2(&actions, io->error, 2);
    posix_spawnattr_t attributes;
    int initialized = 0;
    if (!error) {
        error = posix_spawnattr_init(&attributes);
        initialized = !error;
    }
    sigset_t child_mask = *mask, defaults;
    sigdelset(&child_mask, SIGINT);
    sigdelset(&child_mask, SIGQUIT);
    sigdelset(&child_mask, SIGPIPE);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGQUIT);
    sigaddset(&defaults, SIGPIPE);
    if (!error)
        error = posix_spawnattr_setsigmask(&attributes, &child_mask);
    if (!error)
        error = posix_spawnattr_setsigdefault(&attributes, &defaults);
    if (!error)
        error = posix_spawnattr_setflags(
            &attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    if (!error)
        error = posix_spawn(pid, path, &actions, &attributes, argv, environ);
    if (initialized)
        posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    return error;
}

enum { BACKGROUND_LIMIT = 16 };
static pid_t background[BACKGROUND_LIMIT];

struct pipe_notice {
    int fd;
    const char *line;
    size_t len;
    sigset_t mask;
};

/* Purpose: Try one write on the nonblocking, write-only pipe descriptor.
 * Args: data borrows the notice until the caller joins this thread.
 * Rets: NULL. Notes: Write-generated SIGPIPE expires with this thread.
 */
static void *write_pipe_notice(void *data)
{
    const struct pipe_notice *notice = data;
    /* Thread startup wrappers can restore the creator's mask. */
    if (!pthread_sigmask(SIG_BLOCK, &notice->mask, NULL))
        (void)write(notice->fd, notice->line, notice->len);
    return NULL;
}

/* Purpose: Keep a broken pipe's SIGPIPE out of the caller's pending signals.
 * Args: fd is write-only and nonblocking; line and len describe the notice.
 * Rets: void. Notes: No waiting for pipe capacity and no signal dequeue.
 */
static void try_pipe_notice(int fd, const char *line, size_t len)
{
    struct pipe_notice notice = {.fd = fd, .line = line, .len = len};
    sigset_t saved;
    pthread_t writer;
    if (sigfillset(&notice.mask) ||
        pthread_sigmask(SIG_BLOCK, &notice.mask, &saved))
        return;
    int error = pthread_create(&writer, NULL, write_pipe_notice, &notice);
    if (pthread_sigmask(SIG_SETMASK, &saved, NULL))
        abort();
    if (!error && pthread_join(writer, NULL))
        abort();
}

/* Purpose: Try one short notice without waiting for stderr capacity.
 * Args: line has len bytes. The caller checked that stderr is writable and
 * is a pipe (fifo is nonzero) or a terminal (fifo is zero).
 * Rets: void. Notes: Do not change inherited descriptor flags.
 */
void host_try_stderr_notice(const char *line, size_t len, int fifo)
{
    /* A separate write-only description preserves the inherited flags
     * without adding a pipe reader. If no readers remain, skip the notice.
     */
    int fd = open("/proc/self/fd/2",
                  O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0)
        return;
    if (fifo) {
        try_pipe_notice(fd, line, len);
    } else {
        /* Do not suspend idle maintenance for terminal job control. */
        sigset_t block, saved;
        sigemptyset(&block);
        sigaddset(&block, SIGTTOU);
        if (!pthread_sigmask(SIG_BLOCK, &block, &saved)) {
            (void)write(fd, line, len);
            pthread_sigmask(SIG_SETMASK, &saved, NULL);
        }
    }
    close(fd);
}

/* Purpose: Try one short job notice without waiting for stderr capacity.
 * Args: format and optional printf arguments form one complete notice.
 * Rets: void. Notes: Drop notices for unsupported or unwritable sinks.
 */
static void background_notice(const char *format, ...)
    __attribute__((format(printf, 1, 2)));
static void background_notice(const char *format, ...)
{
    int flags = fcntl(STDERR_FILENO, F_GETFL);
    if (flags < 0 || (flags & O_PATH) || (flags & O_ACCMODE) == O_RDONLY)
        return;
    struct stat info;
    if (fstat(STDERR_FILENO, &info))
        return;
    const int fifo = S_ISFIFO(info.st_mode);
    const int socket = S_ISSOCK(info.st_mode);
    const int terminal = S_ISCHR(info.st_mode) && isatty(STDERR_FILENO);
    if (!fifo && !socket && !terminal)
        return;

    char line[256];
    va_list ap;
    va_start(ap, format);
    int len = vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
    if (len <= 0 || (size_t)len >= sizeof(line))
        return;
    if (socket)
        (void)send(STDERR_FILENO, line, (size_t)len,
                   MSG_DONTWAIT | MSG_NOSIGNAL);
    else
        host_try_stderr_notice(line, (size_t)len, fifo);
}

/* Purpose: Start one explicitly registered executable without waiting.
 * Args: path and argv are borrowed until posix_spawn returns.
 * Rets: 0 on launch, 1 on setup/limit failure, 126 on spawn failure.
 * Notes: Use the direct child PID as the job ID while it is tracked.
 */
int host_background_start(const char *path, char **argv)
{
    int slot = 0;
    (void)host_background_poll();
    while (slot < BACKGROUND_LIMIT && background[slot] != 0)
        ++slot;
    if (slot == BACKGROUND_LIMIT) {
        fputs("aishell: background job limit reached\n", stderr);
        return 1;
    }
    sigset_t mask;
    if (fflush(stdout) != 0 || pthread_sigmask(SIG_SETMASK, NULL, &mask))
        return 1;
    int input = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (input < 0) {
        fprintf(stderr, "aishell: /dev/null: %s\n", strerror(errno));
        return 1;
    }
    aishell_stage_v1 io = {.input = input, .output = STDOUT_FILENO,
                           .error = STDERR_FILENO};
    int error = spawn_stage(path, argv, &io, &mask, &background[slot]);
    close(input);
    if (error) {
        background[slot] = 0;
        fprintf(stderr, "aishell: %s: %s\n", path, strerror(error));
        return 126;
    }
    background_notice("aishell: [%ld] started\n", (long)background[slot]);
    return 0;
}

/* Purpose: Collect only children owned by the background table.
 * Args: flags are 0 to wait or WNOHANG to check once per slot.
 * Rets: 1 if any jobs remain, otherwise 0. Notices are best effort.
 */
static int collect_background(int flags)
{
    int pending = 0;
    for (int i = 0; i < BACKGROUND_LIMIT; ++i) {
        pid_t pid = background[i];
        if (pid == 0)
            continue;
        int status, retry;
        pid_t result;
        do {
            result = waitpid(pid, &status, flags);
            retry = (result < 0 && errno == EINTR) ||
                    (result > 0 && !WIFEXITED(status) && !WIFSIGNALED(status));
        } while (!flags && retry);
        if (result == 0 || retry) {
            pending = 1;
            continue;
        }
        background[i] = 0;
        if (result < 0)
            background_notice("aishell: [%ld] cannot collect: %s\n",
                              (long)pid, strerror(errno));
        else
            background_notice("aishell: [%ld] done (%d)\n", (long)pid,
                              WIFEXITED(status) ? WEXITSTATUS(status)
                                                : 128 + WTERMSIG(status));
    }
    return pending;
}

/* Purpose: Collect finished jobs before or during the input wait.
 * Args: none. Rets: 1 if any jobs remain, otherwise 0.
 */
int host_background_poll(void) { return collect_background(WNOHANG); }

/* Purpose: Finish and report remaining finite jobs at local loop shutdown.
 * Args: none. Rets: void; never change the foreground shell status.
 */
void host_background_drain(void) { (void)collect_background(0); }

/* Purpose: Launch every stage before joining any producer.
 * Args: p is a fully preflighted plan. Rets: final stage status or 1 on setup.
 */
int host_pipeline_execute(host_pipeline *p)
{
    const int count = p->count;
    if (count < 1 || count > HOST_STAGES)
        return 2;
    stage stages[HOST_STAGES] = {0};
    int pipes[HOST_STAGES - 1][2];
    int made = 0, status = 1, failed = 0, input = -1, output = -1;
    cancellation c = {.wake = {-1, -1}};
    sigemptyset(&c.signals);
    sigaddset(&c.signals, SIGINT);
    sigaddset(&c.signals, SIGQUIT);
    sigset_t blocked = c.signals;
    sigaddset(&blocked, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &blocked, &c.previous))
        return 1;
    if (pipe2(c.wake, O_CLOEXEC | O_NONBLOCK)) {
        int reason = check_signals(&c);
        pthread_sigmask(SIG_SETMASK, &c.previous, NULL);
        return reason > 1 ? 128 + reason : 1;
    }
    module_runtime_workers(1);
    if (p->input_path) {
        if (check_signals(&c))
            goto done;
        input = open_input(p->input_path);
        if (input < 0)
            goto done;
    }
    for (int i = 0; i < count; ++i) {
        if (check_signals(&c))
            goto done;
        stages[i].worker = p->commands[i].worker;
        if (stages[i].worker) {
            status = worker_status(stages[i].worker->prepare(
                p->commands[i].argc, p->commands[i].argv, &stages[i].state));
            if (status)
                goto done;
            stages[i].destroy = stages[i].worker->destroy;
        }
    }
    status = 1;
    for (; made < count - 1; ++made) {
        if (check_signals(&c) || pipe2(pipes[made], O_CLOEXEC))
            goto done;
    }
    if (p->output_path) {
        if (check_signals(&c))
            goto done;
        output = open_output(p->output_path);
        if (output < 0)
            goto done;
    }
    for (int i = 0; i < count; ++i) {
        stage *s = &stages[i];
        if (check_signals(&c)) {
            failed = 1;
            break;
        }
        int in = i ? pipes[i - 1][0] : (input >= 0 ? input : 0);
        int out = i + 1 < count ? pipes[i][1] : (output >= 0 ? output : 1);
        s->io = (aishell_stage_v1){
            sizeof(s->io), AISHELL_EXECUTION_V1, in, out, 2, c.wake[0], &c,
            cancelled};
        if (s->worker) {
            s->io.input = worker_endpoint(in, 0);
            s->io.output = worker_endpoint(out, 1);
            s->io.error = worker_endpoint(2, 1);
            if (s->io.input < 0 || s->io.output < 0 || s->io.error < 0 ||
                pthread_create(&s->thread, NULL, run_stage, s)) {
                if (s->io.input >= 0)
                    close(s->io.input);
                if (s->io.output >= 0)
                    close(s->io.output);
                if (s->io.error >= 0)
                    close(s->io.error);
                failed = 1;
                break;
            }
        } else if (spawn_stage(p->commands[i].path, p->commands[i].argv, &s->io,
                               &c.previous, &s->pid)) {
            failed = 1;
            break;
        }
        s->started = 1;
    }
    for (int i = 0; i < made; ++i) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    made = 0;
    if (failed)
        cancel(&c, 1);
    long long deadline = 0;
    int forwarded = 0;
    for (;;) {
        int reason = check_signals(&c);
        if (reason && !forwarded) {
            forwarded = 1;
            deadline = milliseconds() + 250;
            for (int i = 0; i < count; ++i)
                if (stages[i].started && !stages[i].worker)
                    kill(stages[i].pid, reason == 1 ? SIGTERM : reason);
        }
        int remaining = 0;
        for (int i = 0; i < count; ++i) {
            stage *s = &stages[i];
            if (!s->started)
                continue;
            if (s->worker) {
                if (!atomic_load(&s->done)) {
                    ++remaining;
                    continue;
                }
                pthread_join(s->thread, NULL);
            } else {
                int result;
                pid_t got = waitpid(s->pid, &result, WNOHANG);
                if (!got || (got < 0 && errno == EINTR)) {
                    if (reason && milliseconds() >= deadline)
                        kill(s->pid, SIGKILL);
                    ++remaining;
                    continue;
                }
                s->status = got < 0             ? 1
                            : WIFEXITED(result) ? WEXITSTATUS(result)
                                                : 128 + WTERMSIG(result);
            }
            s->started = 0;
        }
        if (!remaining)
            break;
        struct timespec pause = {0, 10000000};
        int sig = sigtimedwait(&c.signals, NULL, &pause);
        if (sig > 0)
            cancel(&c, sig);
    }
    status = failed ? 1 : stages[count - 1].status;
done:
    if (input >= 0)
        close(input);
    if (output >= 0)
        close(output);
    for (int i = 0; i < made; ++i) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    for (int i = 0; i < count; ++i)
        if (stages[i].destroy)
            stages[i].destroy(stages[i].state);
    module_runtime_workers(0);
    int reason = check_signals(&c);
    close(c.wake[0]);
    close(c.wake[1]);
    pthread_sigmask(SIG_SETMASK, &c.previous, NULL);
    return reason > 1 ? 128 + reason : status;
}

/* Purpose: Use the common pipeline lifecycle for one selected worker.
 * Args: worker/argv are borrowed. Rets: command status.
 */
int host_execute_one(const aishell_worker_v1 *worker, int argc, char **argv)
{
    if (argc < 1 || argc > HOST_ARGS)
        return 2;
    host_pipeline p = {.count = 1};
    p.commands[0].argc = argc;
    for (int i = 0; i < argc; ++i)
        p.commands[0].argv[i] = argv[i];
    p.commands[0].worker = worker;
    return host_pipeline_execute(&p);
}

/* Purpose: Use the common pipeline lifecycle for one trusted executable.
 * Args: path is absolute, argv is terminated. Rets: child status.
 */
int host_execute_external(const char *path, char **argv)
{
    host_pipeline p = {.count = 1};
    int argc = 0;
    while (argv[argc] && argc < HOST_ARGS) {
        p.commands[0].argv[argc] = argv[argc];
        ++argc;
    }
    if (argv[argc])
        return 2;
    p.commands[0].argc = argc;
    p.commands[0].path = path;
    return host_pipeline_execute(&p);
}
