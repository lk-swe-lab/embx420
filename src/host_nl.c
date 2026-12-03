/* Summary: Get one typed proposal from a trusted local helper.
 * Purpose: Let the operator approve one ordinary tool call without shell text.
 */
#define _GNU_SOURCE
#include "host_nl.h" /* Laptop feature gate and host_nl_input. */
#ifdef AISHELL_HAS_NL
#include "host_mcp_transport.h" /* Live catalog and ordinary proposal. */
#include "shell.h"     /* shell_confirm_proposal. */
#include <errno.h>      /* errno, EINTR, EAGAIN, ECHILD. */
#include <fcntl.h>      /* fcntl, O_CLOEXEC, O_NONBLOCK, O_WRONLY. */
#include <poll.h>       /* poll, pollfd, POLLIN. */
#include <signal.h>     /* kill, siginfo_t, SIGKILL, CLD_EXITED. */
#include <spawn.h>      /* posix_spawn, file actions, spawn attributes. */
#include <stdio.h>      /* fprintf, fputs, fwrite, fflush, stdout, stderr. */
#include <stdlib.h>     /* free, getenv. */
#include <string.h>     /* strlen. */
#include <sys/mman.h>   /* memfd_create, MFD_CLOEXEC. */
#include <sys/wait.h>   /* waitid, waitpid, P_PID, WEXITED, WNOWAIT, WNOHANG. */
#include <time.h>       /* clock_gettime, CLOCK_MONOTONIC. */
#include <unistd.h>     /* close, pipe2, read, write, lseek. */

#define NL_LIMIT 4096u
#define NL_TIMEOUT_MS 1000

/* Purpose: Read an optional bounded helper deadline without forwarding env.
 * Args: none.
 * Rets: Milliseconds in 1..120000, default 1000, or -1 for invalid input.
 */
static int helper_timeout(void)
{
    const char *text = getenv("BNF_NL_TIMEOUT_MS");
    if (!text)
        return NL_TIMEOUT_MS;
    unsigned value = 0;
    if (!*text)
        return -1;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9' || value > 12000u)
            return -1;
        value = value * 10u + (unsigned)(*text - '0');
        if (value > 120000u)
            return -1;
    }
    return value ? (int)value : -1;
}

/* Purpose: Obtain a monotonic timestamp.
 * Args: none.
 * Rets: Milliseconds, or -1 on failure.
 */
static long long milliseconds(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now))
        return -1;
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Purpose: Put the bounded catalog in an anonymous file for helper stdin.
 * Args: none.
 * Rets: An owned CLOEXEC descriptor, or -1.
 */
static int catalog_fd(void)
{
    host_mcp_reply catalog = {0};
    if (host_mcp_local_catalog(&catalog))
        return -1;
    int fd = memfd_create("aishell-tool-catalog", MFD_CLOEXEC);
    if (fd >= 0) {
        size_t offset = 0;
        while (offset < catalog.size) {
            ssize_t n = write(fd, catalog.data + offset, catalog.size - offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            offset += (size_t)n;
        }
        if (offset != catalog.size || lseek(fd, 0, SEEK_SET) < 0) {
            close(fd);
            fd = -1;
        }
    }
    free(catalog.data);
    return fd;
}

/* Purpose: Start the trusted executable with only query and catalog inputs.
 * Args: path/query are borrowed; input and output are borrowed FDs >= 3;
 * pid receives the direct child's PID on success.
 * Rets: 0 on success, nonzero on a setup or spawn error.
 */
static int spawn_helper(const char *path, char *query, int input, int output,
                        pid_t *pid)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    int rc = posix_spawn_file_actions_init(&fa);
    if (rc)
        return rc;
    rc = posix_spawnattr_init(&attr);
    if (!rc) {
        char *argv[] = {(char *)path, query, NULL};
        char *env[] = {"LC_ALL=C", "PATH=/usr/bin:/bin", NULL};
        rc = posix_spawnattr_setpgroup(&attr, 0) ||
             posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP) ||
             posix_spawn_file_actions_adddup2(&fa, input, 0) ||
             posix_spawn_file_actions_adddup2(&fa, output, 1) ||
             posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0) ||
             posix_spawn_file_actions_addclosefrom_np(&fa, 3) ||
             posix_spawn(pid, path, &fa, &attr, argv, env);
        posix_spawnattr_destroy(&attr);
    }
    posix_spawn_file_actions_destroy(&fa);
    return rc;
}

/* Purpose: Read a bounded proposal and observe child exit without reaping yet.
 * Args: fd is a nonblocking pipe; pid is the child; deadline is monotonic;
 * line holds NL_LIMIT + 2 bytes; observed records the wait state.
 * Rets: Byte count on success, -1 on timeout, protocol or process failure.
 */
static int capture(int fd, pid_t pid, long long deadline, char *line,
                   siginfo_t *observed)
{
    size_t size = 0;
    int eof = 0;
    for (;;) {
        long long now = milliseconds();
        if (now < 0 || now >= deadline)
            return -1;
        if (!observed->si_pid &&
            waitid(P_PID, (id_t)pid, observed, WEXITED | WNOHANG | WNOWAIT)) {
            if (errno == EINTR)
                continue;
            if (errno == ECHILD)
                observed->si_pid = -1;
            return -1;
        }
        if (observed->si_pid &&
            (observed->si_code != CLD_EXITED || observed->si_status != 0))
            return -1;
        if (!eof) {
            ssize_t n = read(fd, line + size, NL_LIMIT + 2 - size);
            if (n > 0) {
                size += (size_t)n;
                if (size > NL_LIMIT + 1)
                    return -1;
                continue;
            }
            if (n == 0)
                eof = 1;
            else if (errno != EAGAIN && errno != EINTR)
                return -1;
        }
        if (eof && observed->si_pid)
            return (int)size;
        struct pollfd pfd = {fd, POLLIN, 0};
        int delay = deadline - now > 10 ? 10 : (int)(deadline - now);
        if (poll(eof ? NULL : &pfd, eof ? 0u : 1u, delay) < 0 && errno != EINTR)
            return -1;
    }
}

/* Purpose: Run and clean up one helper before its output is used.
 * Args: path/query select the executable; line holds NL_LIMIT + 2 bytes.
 * Rets: Byte count or -1 on failure.
 */
static int helper_output(const char *path, char *query, char *line)
{
    int timeout = helper_timeout();
    if (timeout < 0)
        return -1;
    int input = catalog_fd();
    if (input < 0)
        return -1;
    int ends[2];
    if (pipe2(ends, O_CLOEXEC)) {
        close(input);
        return -1;
    }
    long long start = milliseconds();
    pid_t pid;
    int failed = start < 0 || fcntl(ends[0], F_SETFL, O_NONBLOCK) < 0 ||
                 spawn_helper(path, query, input, ends[1], &pid);
    close(input);
    close(ends[1]);
    if (failed) {
        close(ends[0]);
        return -1;
    }
    siginfo_t observed = {0};
    int count = capture(ends[0], pid, start + timeout, line, &observed);
    close(ends[0]);
    /* Keep the PID reserved until after the last process-group signal. */
    if (observed.si_pid >= 0) {
        kill(-pid, SIGKILL);
        if (!observed.si_pid)
            kill(pid, SIGKILL);
        pid_t reaped;
        do {
            reaped = waitpid(pid, NULL, 0);
        } while (reaped < 0 && errno == EINTR);
        if (reaped != pid)
            return -1;
    }
    return count;
}

/* Purpose: Accept an opt-in local query and run one confirmed typed call.
 * Args: query is borrowed; status is updated only on execution.
 * Rets: 0 handled (including decline); -1 ends input on protocol failure.
 */
int host_nl_input(char *query, int *status)
{
    const char *path = getenv("BNF_NL_HELPER");
    if (!path || *path != '/' || !*query || strlen(query) > NL_LIMIT) {
        fputs("@ input: set an absolute BNF_NL_HELPER; query: 1..4096 bytes\n",
              stderr);
        return -1;
    }
    char line[NL_LIMIT + 2];
    int count = helper_output(path, query, line);
    if (count > 0 && line[count - 1] == '\n')
        --count;
    if (count <= 0 || (unsigned)count > NL_LIMIT) {
        fputs("@ input: helper failure or output limit\n", stderr);
        return -1;
    }
    for (int i = 0; i < count; ++i) {
        if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126) {
            fputs("@ input: output is not one printable JSON line\n", stderr);
            return -1;
        }
    }
    line[count] = '\0';
    host_mcp_reply reply = {0};
    int result = host_mcp_local_proposal(line, shell_confirm_proposal, &reply);
    if (result < 0) {
        fputs("@ input: proposal, confirmation or local dispatch failed\n",
              stderr);
        return -1;
    }
    if (result == 0)
        return 0;
    int error = fwrite(reply.data, 1, reply.size, stdout) != reply.size ||
                fflush(stdout) != 0;
    free(reply.data);
    *status = result == 2;
    if (fprintf(stderr, "@ execution status: %d\n", *status) < 0)
        return -1;
    return error ? -1 : 0;
}
#else
typedef int host_nl_disabled;
#endif
