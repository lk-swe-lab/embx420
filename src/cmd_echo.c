/* Summary: Write literal command arguments and a newline.
 * Purpose: Use the same output logic in Week 3 and in the final host.
 */
#define _POSIX_C_SOURCE 200809L
#include "cmd_echo.h" /* cmd_spec_t, aishell_stage_v1, aishell_worker_v1. */
#include <errno.h>    /* errno, EAGAIN, ECANCELED, EINTR, EIO, EPIPE. */
#include <poll.h>     /* poll, pollfd, POLLIN, POLLOUT. */
#include <pthread.h>  /* pthread_create, join, setcancelstate, sigmask. */
#include <signal.h>   /* sigset_t, sigfillset. */
#include <stdio.h>    /* FILE, dprintf, fputs. */
#include <stdlib.h>   /* abort, malloc, free. */
#include <string.h>   /* strcmp, strlen, strerror. */
#include <unistd.h>   /* write, ssize_t, STDOUT_FILENO, STDERR_FILENO. */

static const char usage[] =
    "Usage: echo [-h | [TEXT ...]]\n"
    "Write literal arguments separated by spaces, then write a newline.\n"
    "  -h  Show this help when used alone.\n";

struct echo_args {
    int argc;
    char **argv;
};

/* Purpose: Wait until the stage can write or is canceled.
 * Args: io is the borrowed stage context; no cancel callback means blocking I/O.
 * Rets: 0 when ready, or -1 with errno on failure.
 */
static int wait_output(const aishell_stage_v1 *io)
{
    if (!io->cancelled)
        return 0;
    struct pollfd fds[] = {{io->output, POLLOUT, 0},
                           {io->cancel_fd, POLLIN, 0}};
    while (!io->cancelled(io->context)) {
        int result = poll(fds, 2, -1);
        if (io->cancelled(io->context) || fds[1].revents)
            break;
        if (result > 0)
            return 0;
        if (result < 0 && errno != EINTR)
            return -1;
    }
    errno = ECANCELED;
    return -1;
}

/* Purpose: Write all bytes to the selected output descriptor.
 * Args: io borrows the descriptors; text is a NUL-terminated string.
 * Rets: 0 on success, or -1 with errno on failure.
 */
static int write_text(const aishell_stage_v1 *io, const char *text)
{
    size_t left = strlen(text);
    while (left != 0) {
        if (wait_output(io) != 0)
            return -1;
        ssize_t count = write(io->output, text, left);
        if (count < 0) {
            if (errno == EINTR || (io->cancelled && errno == EAGAIN))
                continue;
            return -1;
        }
        if (count == 0) {
            errno = EIO;
            return -1;
        }
        text += (size_t)count;
        left -= (size_t)count;
    }
    return 0;
}

/* Purpose: Print help or echo literal arguments to the selected output.
 * Args: args borrows the argument view; io borrows stage descriptors.
 * Rets: 0 on success or -1 with errno on failure.
 */
static int write_echo(const struct echo_args *args, const aishell_stage_v1 *io)
{
    if (args->argc == 2 && strcmp(args->argv[1], "-h") == 0)
        return write_text(io, usage);
    for (int i = 1; i < args->argc; ++i)
        if ((i > 1 && write_text(io, " ") != 0) ||
            write_text(io, args->argv[i]) != 0)
            return -1;
    return write_text(io, "\n");
}

/* Purpose: Report a write failure unless the operation was canceled.
 * Args: io borrows the error descriptor; error is the saved error number.
 * Rets: 1, the command failure status.
 */
static int write_failure(const aishell_stage_v1 *io, int error)
{
    if (error != ECANCELED)
        dprintf(io->error, "echo: cannot write: %s\n", strerror(error));
    return 1;
}

/* Purpose: Run echo on a worker that already blocks SIGPIPE.
 * Args: data borrows the argument view; io borrows stage descriptors.
 * Rets: Command status.
 */
static int run_echo(void *data, const aishell_stage_v1 *io)
{
    return write_echo(data, io) == 0 ? 0 : write_failure(io, errno);
}

struct direct_echo {
    struct echo_args args;
    aishell_stage_v1 io;
    sigset_t mask;
    int error;
};

/* Purpose: Write stdout with SIGPIPE blocked in a private thread.
 * Args: data borrows the invocation until the caller joins this thread.
 * Rets: NULL; the write result is stored in data.
 * Notes: A write-generated SIGPIPE stays pending only until this thread exits.
 */
static void *write_direct(void *data)
{
    struct direct_echo *call = data;
    /* Thread startup wrappers can restore the creator's mask. */
    call->error = pthread_sigmask(SIG_BLOCK, &call->mask, NULL);
    if (call->error == 0 && write_echo(&call->args, &call->io) != 0)
        call->error = errno;
    return NULL;
}

/* Purpose: Run echo without adding SIGPIPE to the caller's pending signals.
 * Args: argc and argv are the borrowed invocation arguments.
 * Rets: Command status.
 * Notes: Report errors on the caller. Defer cancellation until after join.
 */
static int run_direct(int argc, char **argv)
{
    struct direct_echo call = {
        .args = {argc, argv},
        .io = {.output = STDOUT_FILENO, .error = STDERR_FILENO},
    };
    if (sigfillset(&call.mask) != 0)
        return write_failure(&call.io, errno);
    int cancel_state;
    int error = pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state);
    if (error != 0)
        return write_failure(&call.io, error);

    /* The writer inherits the blocked mask. Restore before waiting for it. */
    sigset_t previous;
    pthread_t writer;
    error = pthread_sigmask(SIG_BLOCK, &call.mask, &previous);
    if (error == 0) {
        error = pthread_create(&writer, NULL, write_direct, &call);
        if (pthread_sigmask(SIG_SETMASK, &previous, NULL) != 0)
            abort();
    }
    if (error == 0) {
        /* This is the only joiner. Do not return if it did not join. */
        if (pthread_join(writer, NULL) != 0)
            abort();
        error = call.error;
    }
    pthread_setcancelstate(cancel_state, NULL);
    return error == 0 ? 0 : write_failure(&call.io, error);
}

/* Purpose: Keep the borrowed argument view for one worker invocation.
 * Args: argc and argv describe the command; state receives owned storage.
 * Rets: 0 on success or 1 on allocation failure.
 */
static int prepare(int argc, char **argv, void **state)
{
    struct echo_args *args = malloc(sizeof(*args));
    *state = args;
    if (!args)
        return 1;
    *args = (struct echo_args){argc, argv};
    return 0;
}

/* Purpose: Print the same usage text that the command uses for -h.
 * Args: out is the borrowed help stream.
 * Rets: void.
 */
static void print_usage(FILE *out)
{
    fputs(usage, out);
}

const cmd_spec_t cmd_echo_spec = {
    .name = "echo",
    .summary = "Write arguments to standard output.",
    .run = run_direct,
    .print_usage = print_usage,
};

const aishell_worker_v1 cmd_echo_worker = {
    sizeof(aishell_worker_v1), "echo", prepare, run_echo, free
};
