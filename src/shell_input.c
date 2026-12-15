#include "shell.h"        /* shell_dispatch and shell_loop. */
#include "host_catalog.h" /* Optional interactive inventory. */
#include <ctype.h>        /* isspace. */
#include <errno.h>        /* errno, EINTR, EOVERFLOW. */
#include <limits.h>       /* INT_MAX. */
#include <stdint.h>       /* SIZE_MAX. */
#include <stdlib.h>       /* malloc, realloc, free. */
#include <unistd.h>       /* read, isatty, STDIN_FILENO. */
#include <stdio.h>        /* fputc, fputs, fprintf, fflush, ferror, streams. */
#include <string.h>       /* strerror. */

/* Purpose: Read one command line without consuming builtin data bytes.
 * Args: line receives owned bytes; length receives size; limit is 0 or max;
 * wait_input waits without reading; first and complete receive byte/newline.
 * Rets: 1 line, 0 EOF, -1 resource/I/O error, -2 NUL, -3 over limit.
 * Notes: Borrow stdin; retry EINTR; drain invalid lines through newline.
 */
static int read_line(char **line, size_t *length, size_t limit,
                     int (*wait_input)(void), char *first, int *complete)
{
    size_t size = 0;
    size_t capacity = 0;
    int invalid = 0;
    for (;;) {
        char byte = '\0';
        if (wait_input && wait_input() < 0)
            return -1;
        ssize_t got = read(STDIN_FILENO, &byte, 1);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (got == 0 || byte == '\n') {
            *complete = got != 0;
            if (invalid)
                return invalid;
            if (got == 0 && size == 0)
                return 0;
            if (*line == NULL) {
                *line = malloc(1);
                if (*line == NULL)
                    return -1;
            }
            (*line)[size] = '\0';
            *length = size;
            return 1;
        }
        if (invalid)
            continue;
        if (size == 0)
            *first = byte;
        if (byte == '\0' || (limit && size == limit)) {
            invalid = byte == '\0' ? -2 : -3;
            continue;
        }
        if (size + 1 >= capacity) {
            if (capacity > SIZE_MAX / 2) {
                errno = EOVERFLOW;
                return -1;
            }
            size_t next = capacity == 0 ? 256 : capacity * 2;
            if (limit && next - 1 > limit)
                next = limit + 1;
            char *grown = realloc(*line, next);
            if (grown == NULL)
                return -1;
            *line = grown;
            capacity = next;
        }
        (*line)[size++] = byte;
    }
}

#ifndef AISHELL_MAIN_BNFC
/* Purpose: Split a mutable command line into borrowed argument strings.
 * Args: line owns length bytes; argc/argv receive count and pointer array.
 * Rets: 0 success, 1 resource failure, 2 syntax error.
 * Notes: Free argv before line; no command retains these pointers.
 */
static int split_line(char *line, size_t length, int *argc, char ***argv)
{
    if (length >= INT_MAX || length + 1 > SIZE_MAX / sizeof(**argv)) {
        fputs("main: command line too large\n", stderr);
        return 1;
    }
    *argv = malloc((length + 1) * sizeof(**argv));
    if (*argv == NULL) {
        fputs("main: cannot allocate arguments\n", stderr);
        return 1;
    }
    *argc = 0;
    char *cursor = line;
    char *end = line + length;
    char *output = line;
    while (cursor < end) {
        while (cursor < end && isspace((unsigned char)*cursor))
            ++cursor;
        if (cursor == end)
            break;
        (*argv)[(*argc)++] = output;
        char quote = '\0';
        while (cursor < end) {
            char byte = *cursor;
            if (quote == '\0' && isspace((unsigned char)byte))
                break;
            ++cursor;
            if (byte == '\\' && quote != '\'') {
                if (cursor == end) {
                    fputs("main: syntax error: dangling escape\n", stderr);
                    return 2;
                }
                *output++ = *cursor++;
            } else if (byte == quote) {
                quote = '\0';
            } else if (quote == '\0' && (byte == '\'' || byte == '"')) {
                quote = byte;
            } else if (quote == '\0' &&
                       (byte == '|' || byte == '&' || byte == ';' ||
                        byte == '<' || byte == '>')) {
                fputs("main: syntax error: unsupported operator\n", stderr);
                return 2;
            } else {
                *output++ = byte;
            }
        }
        if (quote != '\0') {
            fputs("main: syntax error: unterminated quote\n", stderr);
            return 2;
        }
        /* Advance over delimiters before overwriting their first byte. */
        while (cursor < end && isspace((unsigned char)*cursor))
            ++cursor;
        *output++ = '\0';
    }
    (*argv)[*argc] = NULL;
    return 0;
}

#endif

/* Purpose: Execute commands through EOF or exit using invocation-owned lines.
 * Args: limit is 0 or the line byte limit; wait_input/propose are optional.
 * Rets: Last nonblank status, initially 0; 1 on input/resource/output failure.
 * Notes: Commands and parser share borrowed stdin without parser read-ahead.
 */
int shell_loop_propose(size_t limit, int (*wait_input)(void),
                       int (*propose)(char *, int *))
{
    int status = 0;
    int interactive = isatty(STDIN_FILENO);
    if (interactive && host_catalog_ready() && host_catalog_list(0, 0))
        return 1;
    for (;;) {
        if (interactive &&
            (fputs("$ ", stderr) == EOF || fflush(stderr) != 0))
            return 1;
        char *line = NULL;
        size_t length = 0;
        char first = 0;
        int complete = 0;
        int result = read_line(&line, &length, limit, wait_input,
                               &first, &complete);
        if (result <= 0) {
            free(line);
            if (result == 0)
                return status;
            if (propose && first == '@') {
                fputs("@ input: invalid query line\n", stderr);
                return 1;
            }
            if (result == -2 || result == -3) {
                fputs(result == -2 ? "main: syntax error: NUL byte\n"
                                   : "aishell: syntax error: line too long\n",
                      stderr);
                status = 2;
                continue;
            }
            fprintf(stderr, "main: standard input: %s\n", strerror(errno));
            return 1;
        }
        if (propose && first == '@') {
            result = propose(line + 1, &status);
            free(line);
            if (result < 0)
                return 1;
            continue;
        }
        int stop = 0;
#ifdef AISHELL_MAIN_BNFC
        status = shell_line_executor(line, &stop, status);
        free(line);
        if (stop || ferror(stdout))
            return status;
#else
        int argc = 0;
        char **argv = NULL;
        result = split_line(line, length, &argc, &argv);
        if (result != 0)
            status = result;
        else if (argc != 0)
            status = shell_dispatch(argc, argv, &stop, status);
        free(argv);
        free(line);
        if (stop || result == 1 || ferror(stdout))
            return status;
#endif
    }
}

/* Purpose: Display exact validated text and consume one approval line.
 * Args: proposal is printable ASCII; description borrows live MCP metadata.
 * Rets: 1 exact approval, 0 refusal or EOF, -1 input/output failure.
 * Notes: Escape non-ASCII/control description bytes for terminal display.
 * Do not service MCP while waiting; keep tool routes fixed.
 */
int shell_confirm_proposal(const char *proposal, const char *description)
{
    if (fputs("@ description:\n", stderr) == EOF)
        return -1;
    for (const unsigned char *p = (const unsigned char *)description; *p; ++p) {
        if (*p < 32 || *p > 126) {
            if (fprintf(stderr, "\\x%02x", (unsigned)*p) < 0)
                return -1;
        } else if (fputc(*p, stderr) == EOF) {
            return -1;
        }
    }
    if (fprintf(stderr, "\n@ proposal:\n%s\nType yes to run: ", proposal) < 0 ||
        fflush(stderr) != 0)
        return -1;
    char *answer = NULL;
    char first = 0;
    size_t size = 0;
    int complete = 0;
    int result = read_line(&answer, &size, 4096, NULL, &first, &complete);
    int approved = result == 1 && complete && !strcmp(answer, "yes");
    free(answer);
    if (result < 0)
        return -1;
    if (!approved && fputs("@ declined\n", stderr) == EOF)
        return -1;
    return approved;
}

/* Purpose: Run without a proposal hook.
 * Args: limit is 0 or the line byte limit; wait_input is optional.
 * Rets: Shell status.
 */
int shell_loop_wait(size_t limit, int (*wait_input)(void))
{
    return shell_loop_propose(limit, wait_input, NULL);
}

/* Purpose: Run a bounded loop without an input wait hook.
 * Args: limit is 0 or the line byte limit. Rets: Shell status.
 */
int shell_loop_bounded(size_t limit) { return shell_loop_wait(limit, NULL); }

/* Purpose: Keep the legacy shell's unbounded input policy.
 * Args: none. Rets: shell status.
 */
int shell_loop(void) { return shell_loop_bounded(0); }
