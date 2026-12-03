/* Summary: Check the caller's SIGPIPE state after a failed direct echo.
 * Purpose: Distinguish queued caller signals from a broken write's signal.
 */
#define _GNU_SOURCE
#include "cmd_echo.h" /* cmd_echo_spec. */
#include <assert.h>   /* assert. */
#include <errno.h>    /* errno, EAGAIN. */
#include <pthread.h>  /* pthread_self, pthread_sigqueue, pthread_sigmask. */
#include <signal.h>   /* sigaction, sigqueue, sigtimedwait, SIGPIPE. */
#include <stdio.h>    /* fprintf, stderr. */
#include <string.h>   /* strcmp. */
#include <time.h>     /* timespec. */
#include <unistd.h>   /* close, dup2, getpid, pipe, STDOUT_FILENO. */

/* Purpose: Fail if a SIGPIPE handler runs during the echo call.
 * Args: signo is the signal number.
 * Rets: void.
 */
static void unexpected_handler(int signo)
{
    (void)signo;
    assert(!"unexpected SIGPIPE delivery");
}

/* Purpose: Compare the membership of two signal masks.
 * Args: a and b point to the masks.
 * Rets: void.
 */
static void check_mask(const sigset_t *a, const sigset_t *b)
{
    for (int signo = 1; signo < NSIG; ++signo)
        assert(sigismember(a, signo) == sigismember(b, signo));
}

/* Purpose: Invoke direct echo with a closed pipe and check pending signals.
 * Args: argv[1] selects which caller signals to queue, or none.
 * Rets: 0 when caller state is preserved; 1 on a pending-signal mismatch.
 */
int main(int argc, char **argv)
{
    assert(argc == 2);
    int process = !strcmp(argv[1], "process") || !strcmp(argv[1], "both");
    int thread = !strcmp(argv[1], "thread") || !strcmp(argv[1], "both");
    assert(process || thread || !strcmp(argv[1], "none"));
    sigset_t pipes, desired, before, after;
    assert(sigemptyset(&pipes) == 0);
    assert(sigaddset(&pipes, SIGPIPE) == 0);
    assert(sigemptyset(&desired) == 0);
    assert(sigaddset(&desired, SIGUSR1) == 0);
    if (process || thread)
        assert(sigaddset(&desired, SIGPIPE) == 0);
    assert(pthread_sigmask(SIG_SETMASK, &desired, NULL) == 0);
    assert(pthread_sigmask(SIG_SETMASK, NULL, &before) == 0);

    struct sigaction action = {.sa_handler = unexpected_handler,
                               .sa_flags = SA_RESTART};
    struct sigaction saved, actual;
    assert(sigemptyset(&action.sa_mask) == 0);
    assert(sigaddset(&action.sa_mask, SIGUSR2) == 0);
    assert(sigaction(SIGPIPE, &action, NULL) == 0);
    assert(sigaction(SIGPIPE, NULL, &saved) == 0);
    if (process)
        assert(sigqueue(getpid(), SIGPIPE, (union sigval){.sival_int = 31}) == 0);
    if (thread)
        assert(pthread_sigqueue(pthread_self(), SIGPIPE,
                                (union sigval){.sival_int = 47}) == 0);

    int fds[2];
    assert(pipe(fds) == 0);
    assert(close(fds[0]) == 0);
    assert(dup2(fds[1], STDOUT_FILENO) == STDOUT_FILENO);
    assert(close(fds[1]) == 0);
    char name[] = "echo", operand[] = "broken";
    char *args[] = {name, operand, NULL};
    assert(cmd_echo_spec.run(2, args) == 1);
    assert(pthread_sigmask(SIG_SETMASK, NULL, &after) == 0);
    check_mask(&before, &after);
    assert(sigaction(SIGPIPE, NULL, &actual) == 0);
    assert(saved.sa_handler == actual.sa_handler);
    assert(saved.sa_flags == actual.sa_flags);
    check_mask(&saved.sa_mask, &actual.sa_mask);

    assert(pthread_sigmask(SIG_BLOCK, &pipes, NULL) == 0);
    const struct timespec zero = {0};
    siginfo_t info;
    int extra = 0;
    while (sigtimedwait(&pipes, &info, &zero) == SIGPIPE) {
        if (process && info.si_code == SI_QUEUE && info.si_value.sival_int == 31)
            process = 0;
        else if (thread && info.si_code == SI_QUEUE &&
                 info.si_value.sival_int == 47)
            thread = 0;
        else
            ++extra;
    }
    assert(errno == EAGAIN);
    if (process || thread || extra) {
        fprintf(stderr, "%s: missing process=%d thread=%d; extra SIGPIPE=%d\n",
                argv[1], process, thread, extra);
        return 1;
    }
    return 0;
}
