/* Summary: List the environment without changing process state.
 * Purpose: Supply the course env command as a catalog-only module.
 */
#define _POSIX_C_SOURCE 200809L
#include "cmd_env.h"   /* cmd_spec_t, cmd_metadata_visitor. */
#include "cmd_lines.h" /* lines_write, lines_utf8, lines_quote. */
#include <argtable3.h> /* Argument definitions, parsing and help. */
#include <errno.h>     /* errno, EIO, ENOMEM, EILSEQ. */
#include <stdint.h>    /* SIZE_MAX. */
#include <stdio.h>     /* FILE, fprintf, fputs, fflush, ferror, clearerr. */
#include <stdlib.h>    /* malloc, free, qsort. */
#include <string.h>    /* strchr, strlen, memcpy, memcmp, strcmp, strerror. */
#include <unistd.h>    /* optarg, optind, opterr, optopt. */

extern char **environ;
enum { HELP, JSON, END, ARG_COUNT };
struct row {
    const char *text;
    size_t key;
    size_t index;
};

/* Purpose: Define the shared parsing and help table.
 * Args: table receives owned argument entries.
 * Rets: Nonzero on allocation failure, zero on success.
 */
static int arguments_build(void **table)
{
    table[HELP] = arg_lit0("h", "help", "Show help and exit.");
    table[JSON] = arg_lit0(NULL, "json", "Emit a UTF-8 JSON env object.");
    table[END] = arg_end(20);
    return arg_nullcheck(table);
}

/* Purpose: Describe the supported read-only operation.
 * Args: out is borrowed; table holds parser entries.
 * Rets: void; the caller checks stream errors.
 */
static void help_print(FILE *out, void **table)
{
    fputs("Usage: env", out);
    arg_print_syntax(out, table, "\n\n");
    arg_print_glossary(out, table, "  %-20s %s\n");
    fputs("\nList environment variables sorted by name. Do not change them.\n"
          "Split at the first equals sign; keep the first duplicate name.\n"
          "Ignore entries without a name or equals sign.\n"
          "JSON rejects invalid UTF-8 before writing output.\n"
          "No assignments or command execution are supported.\n"
          "Exit status: 0 success, 1 I/O/resource failure, 2 argument error.\n",
          out);
}

/* Purpose: Sort names as unsigned bytes and retain source order for ties.
 * Args: left and right borrow row records.
 * Rets: Negative, zero or positive comparison.
 */
static int compare(const void *left, const void *right)
{
    const struct row *a = left, *b = right;
    size_t length = a->key < b->key ? a->key : b->key;
    int order = memcmp(a->text, b->text, length);
    if (order)
        return order;
    if (a->key != b->key)
        return a->key < b->key ? -1 : 1;
    return a->index < b->index ? -1 : a->index != b->index;
}

/* Purpose: List valid environment entries without modifying their storage.
 * Args: json selects structured output; environ is borrowed.
 * Rets: Zero on success, -1 on allocation or output failure.
 * Notes: No environment mutation or worker extension is used.
 */
static int environment_print(int json)
{
    size_t count = 0;
    if (environ)
        while (environ[count])
            ++count;
    if (count > SIZE_MAX / sizeof(struct row)) {
        errno = ENOMEM;
        return -1;
    }
    struct row *rows = malloc((count ? count : 1) * sizeof(*rows));
    if (!rows)
        return -1;
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *equals = strchr(environ[i], '=');
        if (equals && equals != environ[i])
            rows[used++] = (struct row){environ[i],
                                       (size_t)(equals - environ[i]), i};
    }
    qsort(rows, used, sizeof(*rows), compare);
    int result = 0;
    if (json) {
        for (size_t i = 0; i < used; ++i) {
            if (i && rows[i].key == rows[i - 1].key &&
                memcmp(rows[i].text, rows[i - 1].text, rows[i].key) == 0)
                continue;
            if (!lines_utf8((const unsigned char *)rows[i].text,
                            strlen(rows[i].text))) {
                errno = EILSEQ;
                result = -1;
                goto done;
            }
        }
        if (lines_write((const unsigned char *)"{\"env\":{", 8) != 0) {
            result = -1;
            goto done;
        }
    }
    size_t emitted = 0;
    for (size_t i = 0; i < used; ++i) {
        if (i && rows[i].key == rows[i - 1].key &&
            memcmp(rows[i].text, rows[i - 1].text, rows[i].key) == 0)
            continue;
        const unsigned char *text = (const unsigned char *)rows[i].text;
        int failed;
        if (json) {
            failed = (emitted &&
                      lines_write((const unsigned char *)",", 1) != 0) ||
                     lines_quote(text, rows[i].key) != 0 ||
                     lines_write((const unsigned char *)":", 1) != 0 ||
                     lines_quote(text + rows[i].key + 1,
                                 strlen(rows[i].text) - rows[i].key - 1) != 0;
        } else {
            failed = lines_write(text, strlen(rows[i].text)) != 0 ||
                     lines_write((const unsigned char *)"\n", 1) != 0;
        }
        ++emitted;
        if (failed) {
            result = -1;
            break;
        }
    }
    if (json && result == 0)
        result = lines_write((const unsigned char *)"}}\n", 3);
done:;
    int error = errno;
    free(rows);
    errno = error;
    return result;
}

/* Purpose: Parse borrowed arguments without changing the caller's getopt view.
 * Args: argc and argv are borrowed invocation inputs.
 * Rets: 0 success, 1 operational failure or 2 argument error.
 */
static int env_run(int argc, char **argv)
{
    if (argc < 1 || !argv)
        return 2;
    int boundary = 0;
    for (int i = 0; i < argc; ++i) {
        if (!argv[i])
            return 2;
        if (i && !boundary && strcmp(argv[i], "--") == 0)
            boundary = 1;
        else if (i && !boundary && argv[i][0] == '-' &&
                 argv[i][1] && argv[i][1] != '-' &&
                 strcmp(argv[i], "-h") != 0) {
            fputs("env: invalid option; use env --help\n", stderr);
            return 2;
        }
    }
    void *table[ARG_COUNT] = {0};
    char **copy = NULL;
    int status = 1;
    if (arguments_build(table) != 0)
        goto failure;
    if ((size_t)argc >= SIZE_MAX / sizeof(*copy)) {
        errno = ENOMEM;
        goto failure;
    }
    copy = malloc(((size_t)argc + 1) * sizeof(*copy));
    if (!copy)
        goto failure;
    memcpy(copy, argv, (size_t)argc * sizeof(*copy));
    copy[argc] = NULL;
    int previous_ind = optind, previous_err = opterr, previous_opt = optopt;
    char *previous_arg = optarg;
    int errors = arg_parse(argc, copy, table);
    optind = previous_ind;
    opterr = previous_err;
    optopt = previous_opt;
    optarg = previous_arg;
    if (errors) {
        arg_print_errors(stderr, table[END], "env");
        fputs("env: use env --help\n", stderr);
        status = 2;
        goto done;
    }
    if (((struct arg_lit *)table[HELP])->count) {
        help_print(stdout, table);
        if (fflush(stdout) != 0 || ferror(stdout)) {
            int error = errno ? errno : EIO;
            clearerr(stdout);
            errno = error;
            goto failure;
        }
    } else if (environment_print(
                   ((struct arg_lit *)table[JSON])->count) != 0) {
        goto failure;
    }
    status = 0;
    goto done;
failure:
    fprintf(stderr, "env: %s\n", strerror(errno));
done:
    free(copy);
    arg_freetable(table, ARG_COUNT);
    return status;
}

/* Purpose: Expose parser-derived usage without reading the environment.
 * Args: out is the borrowed help stream.
 * Rets: void.
 */
static void env_usage(FILE *out)
{
    void *table[ARG_COUNT] = {0};
    if (arguments_build(table) == 0)
        help_print(out, table);
    arg_freetable(table, ARG_COUNT);
}

/* Purpose: Export exactly the parser's argument definitions.
 * Args: visit borrows the table; context is passed unchanged.
 * Rets: Zero on success, -1 on failure.
 */
static int env_metadata(cmd_metadata_visitor visit, void *context)
{
    void *table[ARG_COUNT] = {0};
    int ok = visit && arguments_build(table) == 0 && visit(table, context) == 0;
    arg_freetable(table, ARG_COUNT);
    return ok ? 0 : -1;
}

const cmd_spec_t cmd_env_spec = {
    "env", "List environment variables without changing them.",
    "Read-only listing; no assignments or command execution.",
    env_run, env_usage, env_metadata
};
