/* Summary: Set one parent environment value through the host service.
 * Purpose: Supply the restricted course export command as a package.
 */
#define _POSIX_C_SOURCE 200809L
#include "cmd_export.h" /* cmd_export_spec and optional host service. */
#include "cmd_lines.h"  /* lines_write, lines_quote, lines_utf8. */
#include <argtable3.h>  /* Argument parsing, metadata and help. */
#include <errno.h>      /* errno, ENOMEM. */
#include <stddef.h>     /* offsetof. */
#include <stdint.h>     /* SIZE_MAX. */
#include <stdio.h>      /* FILE, fputs, fprintf, fflush, ferror. */
#include <stdlib.h>     /* malloc, free. */
#include <string.h>     /* strcmp, strchr, strlen, memcpy. */
#include <unistd.h>     /* optind, opterr, optopt, optarg. */

static const aishell_host_v1 *api;
enum { HELP, JSON, ASSIGNMENT, END, ARG_COUNT };

/* Purpose: Bind a borrowed process-lifetime host table.
 * Args: host can be NULL. Rets: void.
 */
void export_bind(const aishell_host_v1 *host) { api = host; }

/* Purpose: Define the shared parser, usage and metadata.
 * Args: table receives owned entries. Rets: Nonzero on allocation failure.
 */
static int arguments_build(void **table)
{
    table[HELP] = arg_lit0("h", "help", "Show help without changing state.");
    table[JSON] = arg_lit0(NULL, "json", "Report key, value and committed.");
    table[ASSIGNMENT] = arg_str0(NULL, NULL, "KEY=VALUE", "Set one value.");
    table[END] = arg_end(20);
    return arg_nullcheck(table);
}

/* Purpose: Print the restricted contract, not full POSIX shell syntax.
 * Args: out and table are borrowed. Rets: void.
 */
static void help_print(FILE *out, void **table)
{
    fputs("Usage: export", out);
    arg_print_syntax(out, table, "\n\n");
    arg_print_glossary(out, table, "  %-20s %s\n");
    fputs("\nSet exactly one KEY=VALUE in the parent environment.\n"
          "KEY uses [A-Za-z_][A-Za-z0-9_]*. Split at the first equals sign.\n"
          "VALUE can be empty or contain more equals signs.\n"
          "Help needs no assignment. All arguments are checked first.\n"
          "JSON requires UTF-8 before commit. Ordinary success is silent.\n"
          "Later children inherit the value; running children do not change.\n"
          "HOME, PATH and helper settings can change later shell behavior.\n"
          "No listing, bare names, expansion or multiple assignments.\n"
          "Exit: 0 success, 1 provider/output failure, 2 syntax error.\n"
          "An output failure after commit does not undo the assignment.\n",
          out);
}

/* Purpose: Parse and validate all inputs before requesting one mutation.
 * Args: argc and argv are borrowed and remain unchanged.
 * Rets: 0 success, 1 provider/output failure, 2 syntax error.
 */
static int export_run(int argc, char **argv)
{
    if (argc < 1 || !argv)
        return 2;
    for (int i = 0; i < argc; ++i)
        if (!argv[i])
            return 2;
    if ((size_t)argc > SIZE_MAX / sizeof(char *) - 2)
        return 1;
    void *table[ARG_COUNT] = {0};
    char **copy = malloc(((size_t)argc + 2) * sizeof(*copy));
    char *key = NULL;
    int status = 1;
    if (!copy || arguments_build(table))
        goto done;
    int used = 1, boundary = argc;
    copy[0] = argv[0];
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--")) {
            boundary = i;
            break;
        }
    for (int i = 1; i < boundary; ++i) {
        if (argv[i][0] != '-')
            continue;
        if (strcmp(argv[i], "-h") && strcmp(argv[i], "--help") &&
            strcmp(argv[i], "--json")) {
            status = 2;
            goto done;
        }
        copy[used++] = argv[i];
    }
    copy[used++] = "--";
    for (int i = 1; i < argc; ++i)
        if ((i < boundary && argv[i][0] != '-') || i > boundary)
            copy[used++] = argv[i];
    copy[used] = NULL;
    int old_ind = optind, old_err = opterr, old_opt = optopt;
    char *old_arg = optarg;
    int errors = arg_parse(used, copy, table);
    optind = old_ind;
    opterr = old_err;
    optopt = old_opt;
    optarg = old_arg;
    if (errors) {
        status = 2;
        goto done;
    }
    struct arg_str *assignment = table[ASSIGNMENT];
    const char *value = NULL;
    if (assignment->count) {
        const char *text = assignment->sval[0];
        const char *equal = strchr(text, '=');
        if (!equal || equal == text) {
            status = 2;
            goto done;
        }
        size_t length = (size_t)(equal - text);
        for (size_t i = 0; i < length; ++i) {
            unsigned char c = (unsigned char)text[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  c == '_' || (i && c >= '0' && c <= '9'))) {
                status = 2;
                goto done;
            }
        }
        value = equal + 1;
        if (((struct arg_lit *)table[JSON])->count &&
            !lines_utf8((const unsigned char *)value, strlen(value))) {
            status = 2;
            goto done;
        }
        key = malloc(length + 1);
        if (!key)
            goto done;
        memcpy(key, text, length);
        key[length] = '\0';
    }
    if (((struct arg_lit *)table[HELP])->count) {
        help_print(stdout, table);
        status = fflush(stdout) || ferror(stdout) ? 1 : 0;
        goto done;
    }
    if (!key) {
        status = 2;
        goto done;
    }
    if (!api || api->version != AISHELL_ABI_V1 ||
        api->size < offsetof(aishell_host_v1, environment_set) +
                    sizeof(api->environment_set) || !api->environment_set ||
        api->environment_set(key, value))
        goto done;
    if (((struct arg_lit *)table[JSON])->count) {
        if (lines_write((const unsigned char *)"{\"key\":", 7) ||
            lines_quote((const unsigned char *)key, strlen(key)) ||
            lines_write((const unsigned char *)",\"value\":", 9) ||
            lines_quote((const unsigned char *)value, strlen(value)) ||
            lines_write((const unsigned char *)",\"committed\":true}\n", 19))
            goto done;
    }
    status = 0;
done:
    if (status)
        fputs(status == 2 ? "export: invalid arguments; use export --help\n" :
              "export: provider or output failure; commit can persist\n",
              stderr);
    free(key);
    free(copy);
    arg_freetable(table, ARG_COUNT);
    return status;
}

/* Purpose: Print usage without a provider or environment read.
 * Args: out is borrowed. Rets: void.
 */
static void export_usage(FILE *out)
{
    void *table[ARG_COUNT] = {0};
    if (!arguments_build(table))
        help_print(out, table);
    arg_freetable(table, ARG_COUNT);
}

/* Purpose: Expose the same argument definitions used by the parser.
 * Args: visit and context are borrowed. Rets: 0 success, -1 failure.
 */
static int export_metadata(cmd_metadata_visitor visit, void *context)
{
    void *table[ARG_COUNT] = {0};
    int ok = visit && !arguments_build(table) && !visit(table, context);
    arg_freetable(table, ARG_COUNT);
    return ok ? 0 : -1;
}

const cmd_spec_t cmd_export_spec = {
    "export", "Set one parent environment value.",
    "Single KEY=VALUE; main-thread host service required.",
    export_run, export_usage, export_metadata
};
