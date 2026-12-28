/* Summary: Get one suggested tool call from a trusted local helper.
 * Purpose: Ask the operator to approve the call before execution.
 *
 * Sequence:
 * 1. The shell removes the leading @ and passes the request to host_nl_input.
 * 2. Check the helper path, request length, and helper time limit.
 * 3. Ask host_mcp_local_catalog for the current non-admin tool list as JSON.
 *    It uses the local tool definitions and visible routes, not a socket.
 * 4. Write the tool list to an anonymous file and rewind it for reading.
 * 5. Start the helper with posix_spawn. Pass the request as one argument.
 *    Connect the file to its stdin and a result pipe to its stdout.
 * 6. The Python helper asks Codex for one suggested tool call.
 * 7. Read one JSON line from the pipe within the byte and time limits.
 *    Collect the child exit status and clean up its process group.
 * 8. Pass the JSON to host_mcp_local_proposal. It checks the tool call,
 *    shows its description and arguments, and asks for an exact yes.
 * 9. On yes, call the local tool once and print its result and status.
 *    Format only when stdin and stdout are terminals; keep other bytes.
 *    On decline, do not call the tool. On error, stop this input path.
 *
 * This module does not send a model request or parse proposals as shell text.
 */

#define _GNU_SOURCE
#include "host_nl.h"    /* Laptop feature gate and host_nl_input. */
#ifdef AISHELL_HAS_NL
#include "host_mcp_transport.h" /* Live catalog and ordinary proposal. */
#include "shell.h"      /* shell_confirm_proposal. */
#include "pkg_json.h"   /* pj_parse, pj_get, pj_free, pj_value. */
#include <errno.h>      /* errno, EINTR, EAGAIN, ECHILD. */
#include <fcntl.h>      /* fcntl, O_CLOEXEC, O_NONBLOCK, O_WRONLY. */
#include <poll.h>       /* poll, pollfd, POLLIN. */
#include <signal.h>     /* kill, siginfo_t, SIGKILL, CLD_EXITED. */
#include <spawn.h>      /* posix_spawn, file actions, spawn attributes. */
#include <stdio.h>      /* fprintf, fputs, fwrite, fflush, snprintf, streams. */
#include <stdlib.h>     /* free, getenv. */
#include <string.h>     /* strlen, strcmp. */
#include <sys/mman.h>   /* memfd_create, MFD_CLOEXEC. */
#include <sys/wait.h>   /* waitid, waitpid, P_PID, WEXITED, WNOWAIT, WNOHANG.*/
#include <time.h>       /* clock_gettime, CLOCK_MONOTONIC. */
#include <unistd.h>     /* close, pipe2, read, write, lseek, isatty, FDs. */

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
    if (host_mcp_local_catalog(&catalog)) {

        return -1;
    }
    /* Copy the catalog bytes into a file that needs no pathname. */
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
        /* Rewind so the helper reads from the start, not the write offset. */
        if (offset != catalog.size || lseek(fd, 0, SEEK_SET) < 0) {
            close(fd);
            fd = -1;
        }
    }
    /* The caller owns fd; the temporary catalog buffer is no longer needed. */
    free(catalog.data);
    return fd;
}

/* Purpose: Start the trusted executable with only query and catalog inputs.
 * Args: path/query are borrowed; input and output are borrowed FDs >= 3;
 * pid receives the direct child's PID on success.
 * Rets: 0 on success, nonzero on a setup or spawn error.
 */
static int spawn_helper(
    const char *path, char *query, int input, int output, pid_t *pid
) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    int rc = posix_spawn_file_actions_init(&fa);
    if (rc) {
        return rc;
    }
    rc = posix_spawnattr_init(&attr);
    if (!rc) {
        /* Pass the query as one argument, not as shell command text. */
        char *argv[] = {(char *)path, query, NULL};
        /* Supply a small environment, not a copy of the host environment. */
        char *env[] = {"LC_ALL=C", "PATH=/usr/bin:/bin", NULL};
        /* Use the child's PID as its process-group ID for later cleanup.
         * Map catalog -> stdin, pipe -> stdout, and discard stderr.
         * Close FDs >= 3 in the child; keep the parent's FDs unchanged.
         */
        rc = posix_spawnattr_setpgroup(&attr, 0) ||
             posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP) ||
             posix_spawn_file_actions_adddup2(&fa, input, 0) ||
             posix_spawn_file_actions_adddup2(&fa, output, 1) ||
             posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY,
                                              0) ||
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
static int capture(
    int fd, pid_t pid, long long deadline, char *line, siginfo_t *observed
) {
    size_t size = 0;
    int eof = 0;

    for (;;) {
        /* Use one elapsed-time deadline; new output does not extend it. */
        long long now = milliseconds();
        if (now < 0 || now >= deadline)
            return -1;
        /* WNOWAIT leaves the child unreaped for process-group cleanup. */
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
        /* Require both pipe EOF and a successful direct-child exit. */
        if (eof && observed->si_pid)
            return (int)size;
        /* Poll for at most 10 ms, then check exit and the deadline again. */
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
    /* The parent reads ends[0]; the helper writes stdout through ends[1]. */
    int ends[2];
    if (pipe2(ends, O_CLOEXEC)) {
        close(input);
        return -1;
    }
    /* Start the deadline before spawn; only the read end is nonblocking. */
    long long start = milliseconds();
    pid_t pid;
    int failed = start < 0 || fcntl(ends[0], F_SETFL, O_NONBLOCK) < 0 ||
                 spawn_helper(path, query, input, ends[1], &pid);
    /* Drop parent copies after spawn; an open write end would prevent EOF. */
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
        /* Signal the group even after normal exit to stop remaining members.
         * Also signal the direct child if its exit has not been observed.
         * Then reap the direct child to release its process-table entry.
         */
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

#define RESULT_DISPLAY_MAX 65536u

typedef struct {
    size_t size;
    int full;
    int error;
} result_writer;

/* Purpose: Write one bounded display fragment.
 * Args: out tracks the limit; text is a NUL-terminated safe fragment.
 * Rets: void; stdout keeps any write error.
 */
static void result_put(result_writer *out, const char *text)
{
    size_t n = strlen(text);
    if (out->full)
        return;
    if (n > RESULT_DISPLAY_MAX - out->size) {
        out->full = 1;
        return;
    }
    out->size += n;
    if (fwrite(text, 1, n, stdout) != n)
        out->error = 1;
}

/* Purpose: Show decoded text without terminal control sequences.
 * Args: out tracks the limit; text is a borrowed decoded JSON string.
 * Rets: void; stdout keeps any write error.
 */
static void result_text(result_writer *out, const char *text)
{
    for (const unsigned char *p = (const unsigned char *)text;
         *p && !out->full; ++p) {
        char safe[5];
        if ((*p >= 32 && *p <= 126) || *p == '\n') {
            safe[0] = (char)*p;
            safe[1] = '\0';
        } else {
            snprintf(safe, sizeof(safe), "\\x%02x", *p);
        }
        result_put(out, safe);
    }
}

/* Purpose: Quote a validated UTF-8 string as terminal-safe ASCII JSON.
 * Args: out tracks the limit; text comes from pj_parse.
 * Rets: void; stdout keeps any write error.
 */
static void result_quote(result_writer *out, const char *text)
{
    result_put(out, "\"");
    const unsigned char *p = (const unsigned char *)text;
    while (*p && !out->full) {
        unsigned c = *p++;
        char safe[13];
        if (c >= 32 && c <= 126 && c != '"' && c != '\\') {
            safe[0] = (char)c;
            safe[1] = '\0';
        } else if (c == '"' || c == '\\') {
            safe[0] = '\\';
            safe[1] = (char)c;
            safe[2] = '\0';
        } else if (c == '\n' || c == '\r' || c == '\t' ||
                   c == '\b' || c == '\f') {
            safe[0] = '\\';
            safe[1] = c == '\n' ? 'n' : c == '\r' ? 'r' :
                      c == '\t' ? 't' : c == '\b' ? 'b' : 'f';
            safe[2] = '\0';
        } else {
            /* The shared decoder has checked all UTF-8 continuation bytes. */
            if (c >= 128) {
                unsigned n = c < 224 ? 1u : c < 240 ? 2u : 3u;
                c &= n == 1 ? 31u : n == 2 ? 15u : 7u;
                while (n--)
                    c = (c << 6) | (*p++ & 63u);
            }
            if (c <= 65535)
                snprintf(safe, sizeof(safe), "\\u%04x", c);
            else {
                c -= 65536;
                snprintf(safe, sizeof(safe), "\\u%04x\\u%04x",
                         55296u + ((c >> 10) & 1023u),
                         56320u + (c & 1023u));
            }
        }
        result_put(out, safe);
    }
    result_put(out, "\"");
}

/* Purpose: Indent a parsed JSON value without emitting unsafe string bytes.
 * Args: out tracks the limit; value is borrowed; depth is parser-bounded.
 * Rets: void; stdout keeps any write error.
 */
static void result_json(result_writer *out, const pj_value *value,
                        unsigned depth)
{
    if (value->type == PJ_STRING) {
        result_quote(out, value->text);
    } else if (value->type != PJ_ARRAY && value->type != PJ_OBJECT) {
        result_put(out, value->text);
    } else {
        int object = value->type == PJ_OBJECT;
        result_put(out, object ? "{" : "[");
        for (const pj_value *p = value->child; p && !out->full; p = p->next) {
            result_put(out, "\n");
            for (unsigned i = 0; i <= depth; ++i)
                result_put(out, "  ");
            if (object) {
                result_quote(out, p->key);
                result_put(out, ": ");
            }
            result_json(out, p, depth + 1);
            if (p->next)
                result_put(out, ",");
        }
        if (value->child) {
            result_put(out, "\n");
            for (unsigned i = 0; i < depth; ++i)
                result_put(out, "  ");
        }
        result_put(out, object ? "}" : "]");
    }
}

/* Purpose: Show a tool reply on terminals, or preserve its exact wire bytes.
 * Args: reply is borrowed and has an exact byte size.
 * Rets: Nonzero on output failure; dispatch status is not changed here.
 */
static int result_output(const host_mcp_reply *reply)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return fwrite(reply->data, 1, reply->size, stdout) != reply->size ||
               fflush(stdout) != 0;
    pj_value *tree = pj_parse(reply->data, reply->size);
    const pj_value *result = pj_get(tree, "result");
    const pj_value *error = pj_get(tree, "error");
    const pj_value *failed = pj_get(result, "isError");
    const pj_value *content = pj_get(result, "content");
    const pj_value *structured = pj_get(result, "structuredContent");
    const pj_value *message = pj_get(error, "message");
    result_writer out = {0};
    int shown = 0;
    int bad = failed && failed->type != PJ_BOOL;
    if (error || (failed && failed->type == PJ_BOOL &&
                  strcmp(failed->text, "true") == 0)) {
        result_put(&out, "Error: ");
        if (message && message->type == PJ_STRING) {
            result_text(&out, message->text);
            result_put(&out, "\n");
            shown = 1;
        }
        /* Errors use their text first, not a duplicate structured status. */
        structured = NULL;
    }
    if (!shown && structured && !bad && !error) {
        result_json(&out, structured, 0);
        result_put(&out, "\n");
        shown = 1;
    }
    if (!shown && !bad && content && content->type == PJ_ARRAY) {
        for (const pj_value *p = content->child; p && !out.full; p = p->next) {
            const pj_value *type = pj_get(p, "type");
            const pj_value *text = pj_get(p, "text");
            if (type && type->type == PJ_STRING &&
                strcmp(type->text, "text") == 0 &&
                text && text->type == PJ_STRING) {
                result_text(&out, text->text);
                size_t n = strlen(text->text);
                if (!n || text->text[n - 1] != '\n')
                    result_put(&out, "\n");
                shown = 1;
            }
        }
    }
    if (!shown) {
        result_put(&out, "@ result: cannot format reply\n");
        /* A short escaped preview is not a substitute success result. */
        size_t n = reply->size < 1024 ? reply->size : 1024;
        for (size_t i = 0; i < n; ++i) {
            unsigned char c = (unsigned char)reply->data[i];
            char safe[5];
            if (c >= 32 && c <= 126) {
                safe[0] = (char)c;
                safe[1] = '\0';
            } else {
                snprintf(safe, sizeof(safe), "\\x%02x", c);
            }
            result_put(&out, safe);
        }
        result_put(&out, reply->size > n ? "\n[preview limited]\n" : "\n");
    }
    if (out.full)
        fputs("\n@ result: display limit\n", stdout);
    pj_free(tree);
    int flush_error = fflush(stdout) != 0;
    return out.error || ferror(stdout) || flush_error;
}

/* Purpose: Accept an opt-in local query and run one confirmed typed call.
 * Args: query is borrowed; status is updated only on execution.
 * Rets: 0 handled (including decline); 
 *       -1 ends input on protocol failure.
 */
int host_nl_input(char *query, int *status)
{
    const char *path = getenv("BNF_NL_HELPER");
    if (!path || *path != '/' || !*query || strlen(query) > NL_LIMIT) {
        fputs(
            "@ input: set an absolute BNF_NL_HELPER; query: 1..4096 bytes\n",
            stderr
        );
        return -1;
    }
    char line[NL_LIMIT + 2];
    if (fputs("@ waiting for model proposal...\n", stderr) == EOF ||
        fflush(stderr) != 0
    )
        return -1;
    /* Finish helper cleanup before checking or using the proposal bytes. */
    int count = helper_output(path, query, line);
    if (count > 0 && line[count - 1] == '\n')
        --count;
    if (count <= 0 || (unsigned)count > NL_LIMIT) {
        fputs("@ input: helper failure or output limit\n", stderr);
        return -1;
    }
    /* Reject controls and extra lines before displaying the proposal. */
    for (int i = 0; i < count; ++i) {
        if ((unsigned char)line[i] < 32 || (unsigned char)line[i] > 126) {
            fputs("@ input: output is not one printable JSON line\n", stderr);
            return -1;
        }
    }
    line[count] = '\0';
    host_mcp_reply reply = {0};
    /* Validate the typed call, then display it and require an exact "yes".
     * The ordinary tool handler runs only after that confirmation.
     */
    int result = host_mcp_local_proposal(line, shell_confirm_proposal, &reply);
    if (result < 0) {
        fputs("@ input: proposal, confirmation or local dispatch failed\n",
              stderr);
        return -1;
    }
    /* A decline has no reply buffer and leaves the previous status intact. */
    if (result == 0)
        return 0;
    /* Execution transfers reply bytes to us; release them after output. */
    int error = result_output(&reply);
    free(reply.data);
    *status = result == 2;
    
    if (fprintf(stderr, "@ execution status: %d\n", *status) < 0) {
        return -1;
    }
    return error ? -1 : 0;
}
#else
typedef int host_nl_disabled;
#endif
