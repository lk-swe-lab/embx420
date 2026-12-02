#define _GNU_SOURCE
#include "host_execute.h"   /* Worker and external execution. */
#include "host_pipeline.h"  /* Complete pipeline plans. */
#include "module_runtime.h" /* Registry lifecycle guard. */
#include <pthread.h>        /* pthread_create, pthread_join, pthread_t. */
#include <stdio.h>          /* snprintf. */
#include <spawn.h>          /* posix_spawn, file actions. */
#include <errno.h>          /* errno, EINTR. */
#include <sys/wait.h>       /* waitpid, child status macros. */
#include <unistd.h>         /* pipe2, close. */
#include <fcntl.h>          /* fcntl, F_GETFL, F_SETFL, F_DUPFD_CLOEXEC, O_*. */
#include <signal.h>         /* Masks, sigtimedwait, kill, signals. */
#include <stdatomic.h>      /* atomic_int, atomic_load, atomic_store. */
#include <time.h>           /* clock_gettime, CLOCK_MONOTONIC, timespec. */
#include <sys/stat.h>       /* fstat, struct stat, S_ISREG. */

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
    int made = 0, status = 1, failed = 0;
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
    for (int i = 0; i < count; ++i) {
        stage *s = &stages[i];
        if (check_signals(&c)) {
            failed = 1;
            break;
        }
        int in = i ? pipes[i - 1][0] : 0;
        int out = i + 1 < count ? pipes[i][1] : 1;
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
