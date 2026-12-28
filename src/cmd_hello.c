#include "cmd_hello.h" /* cmd_spec_t. */
#include "cmd_metadata.h" /* cmd_help_export. */
#include <argtable3.h> /* Argument entries, parsing, cleanup. */
#include <errno.h>     /* errno, EINVAL, ENOMEM. */
#include <getopt.h>    /* optarg, optind, opterr, optopt. */
#include <stdint.h>    /* SIZE_MAX. */
#include <stdio.h>     /* FILE, fprintf, fputs, fflush, ferror, clearerr. */
#include <stdlib.h>    /* malloc, free. */
#include <string.h>    /* memcpy, strcmp, strncmp, strlen, strchr. */
#ifdef HELLO_MCP_TOOL
#include "mcp_text_abi.h" /* Optional text tool descriptor. */
#include "module_abi.h"   /* AISHELL_EXPORT. */
#endif

enum {
    NAME,
    HELP,
    END,
    ARG_COUNT
};

#define HELLO_DEFAULT "world"
static const char long_help[] = "Print a greeting. Default name: "
                                HELLO_DEFAULT ".";

/* Purpose: Write the greeting for either caller.
 * Args: out is borrowed; name is borrowed or NULL for the default.
 * Rets: 0 on success, -1 on output failure.
 */
static int hello_render(FILE *out, const char *name)
{
    return fprintf(out, "Hello, %s!\n", name ? name : HELLO_DEFAULT) < 0
               ? -1 : 0;
}

/* Purpose: Build fresh argument definitions for each use.
 * Args: table receives owned entries.
 * Rets: Zero on success, -1 on allocation failure.
 */
static int arguments_build(void **table)
{
    table[NAME] = arg_str0(NULL, "name", "NAME", "Set the greeting name.");
    table[HELP] = arg_lit0("h", "help", "Show help and exit.");
    table[END] = arg_end(20);

    if (arg_nullcheck(table)) {
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

/* Purpose: Render help from the invocation's argument definitions.
 * Args: out is borrowed; table contains live argument entries.
 * Rets: void; stream errors remain available to the caller.
 */
static void help_print(FILE *out, void **table)
{
    fputs("Usage: ", out);
    fputs(cmd_hello_spec.name, out);
    arg_print_syntax(out, table, "\n");
    fputs(long_help, out);
    fputs("\n", out);
    arg_print_glossary(out, table, "  %-20s %s\n");
}

/* Purpose: Visit the same definitions used for parsing and help.
 * Args: visit borrows each header; context is passed unchanged.
 * Rets: 0 on success, -1 on invalid visitor, allocation failure or stop.
 * Notes: Headers and strings are valid only during each callback.
 */
int hello_visit_arguments(hello_argument_visitor visit, void *context)
{
    if (visit == NULL) {
        errno = EINVAL;
        return -1;
    }
    void *table[ARG_COUNT] = {0};
    int status = arguments_build(table);

    if (status == 0) {
        for (int i = 0; i < END; ++i) {
            if (visit(table[i], context) != 0) {
                status = -1;
                break;
            }
        }
    }
    arg_freetable(table, ARG_COUNT);

    return status;
}

/* Purpose: Parse the invocation and print a greeting.
 * Args: argc and argv are borrowed, including all argument strings.
 * Rets: 0 success, 1 operational failure, 2 argument error.
 */
static int hello_run(int argc, char **argv)
{
    if (argc < 1 || argv == NULL) {
        fputs("hello: invalid module arguments\n", stderr);
        return 2;
    }

    for (int i = 0; i < argc; ++i) {
        if (argv[i] == NULL) {
            fputs("hello: invalid module arguments\n", stderr);
            return 2;
        }
    }
    int export_status = cmd_help_export(&cmd_hello_spec, argc, argv);
    if (export_status >= 0)
        return export_status;
    /* Reject malformed short clusters that can stall dependency parsing.
     * Do not inspect option values or tokens after the explicit boundary.
     */
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            break;
        }
        /* Skip separated values for Argtable's unambiguous name prefixes.
         * Argtable still performs all option validation and parsing.
         */
        size_t length = strlen(argv[i]);
        if (length >= 3 && length <= strlen("--name") &&
            strncmp(argv[i], "--name", length) == 0
        ) {
            if (i + 1 < argc) {
                ++i;
            }
            continue;
        }
        if (argv[i][0] == '-' && argv[i][1] != '\0' && argv[i][1] != '-' &&
            strchr(argv[i] + 2, '-') != NULL
        ) {
            fputs("hello: invalid short option cluster\n", stderr);
            return 2;
        }
    }
    void *table[ARG_COUNT] = {0};
    char **copy = NULL;
    int status = 1;
    if (arguments_build(table) != 0) {
        goto failure;
    }
    if ((size_t)argc + 1 > SIZE_MAX / sizeof(*copy)) {
        goto failure;
    }
    copy = malloc(((size_t)argc + 1) * sizeof(*copy));
    if (copy == NULL) {
        goto failure;
    }
    memcpy(copy, argv, (size_t)argc * sizeof(*copy));
    copy[argc] = NULL;
    char *saved_optarg = optarg;
    int saved_optind = optind;
    int saved_opterr = opterr;
    int saved_optopt = optopt;
    int errors = arg_parse(argc, copy, table);
    optarg = saved_optarg;
    optind = saved_optind;
    opterr = saved_opterr;
    optopt = saved_optopt;
    struct arg_str *name = table[NAME];
    struct arg_end *end = table[END];
    /* Argtable scans an empty string but also reports a missing value.
     * Accept only this single diagnostic; keep all other errors.
     */
    if (errors == 1 && end->count == 1 && end->error[0] == ARG_EMISSARG &&
        name->count == 1 && name->sval[0] != NULL && name->sval[0][0] == '\0'
    ) {
        errors = 0;
    }
    if (errors != 0) {
        arg_print_errors(stderr, table[END], "hello");
        fputs("Try 'hello --help' for usage.\n", stderr);
        status = 2;
        goto done;
    }
    struct arg_lit *help = table[HELP];
    if (help->count) {
        help_print(stdout, table);
    }
    else {
        hello_render(stdout, name->count ? name->sval[0] : NULL);
    }
    if (fflush(stdout) != 0 || ferror(stdout)) {
        clearerr(stdout);
        goto failure;
    }
    status = 0;
    goto done;
failure:
    fputs("hello: allocation or output failure\n", stderr);
done:
    free(copy);
    arg_freetable(table, ARG_COUNT);
    return status;
}

/* Purpose: Show help with fresh argument definitions.
 * Args: out is a borrowed stream.
 * Rets: void.
 */
static void hello_usage(FILE *out)
{
    void *table[ARG_COUNT] = {0};
    if (arguments_build(table) == 0) {
        help_print(out, table);
    }
    else {
        fputs("hello: allocation failure\n", out);
    }
    arg_freetable(table, ARG_COUNT);
}

/* Purpose: Expose the invocation-owned logical grammar to shared exporters.
 * Args: visit borrows the table; context is passed unchanged.
 * Rets: 0 success, -1 on invalid callback, allocation or visitor failure.
 */
static int hello_metadata(cmd_metadata_visitor visit, void *context)
{
    if (visit == NULL) {
        errno = EINVAL;
        return -1;
    }
    void *table[ARG_COUNT] = {0};
    int status = arguments_build(table);

    if (status == 0 && visit(table, context) != 0) {
        status = -1;
    }
    arg_freetable(table, ARG_COUNT);

    return status;
}

cmd_spec_t cmd_hello_spec = {
    "hello",              /* name: command name. */
    "Print a greeting.",  /* summary: short description. */
    long_help,            /* long_help: detailed help text. */
    hello_run,            /* run: parse arguments and run the command. */
    hello_usage,          /* print_usage: print usage and option help. */
    hello_metadata        /* visit_metadata: expose options to exporters. */
};

#ifdef HELLO_MCP_TOOL
typedef struct {
    aishell_text_field_visitor visit;
    void *context;
} hello_tool_visit;

/* Purpose: Describe the real Argtable string argument, not CLI help.
 * Args: table and opaque visit state are borrowed for this call.
 * Rets: 0 on success, nonzero on unsupported grammar or visitor failure.
 */
static int hello_tool_field(void **table, void *opaque)
{
    hello_tool_visit *state = opaque;
    const struct arg_str *name = table[NAME];
    const struct arg_hdr *header = &name->hdr;
    if (!header->longopts || strchr(header->longopts, ',') ||
        header->mincount != 0 || header->maxcount != 1)
        return -1;
    return state->visit(header->longopts, header->glossary, HELLO_DEFAULT,
                        state->context);
}

/* Purpose: Expose the module's optional string input to a typed caller.
 * Args: visit and context are borrowed. Rets: 0 on success, -1 otherwise.
 */
static int hello_tool_describe(aishell_text_field_visitor visit, void *context)
{
    if (!visit)
        return -1;
    hello_tool_visit state = {visit, context};
    return cmd_hello_spec.visit_metadata(hello_tool_field, &state);
}

/* Purpose: Opt the hello module into the typed tool route.
 * Args: none. Rets: Immutable module-owned descriptor.
 */
AISHELL_EXPORT const aishell_text_tool_v1 *aishell_text_tool_entry_v1(void)
{
    static const aishell_text_tool_v1 tool = {
        sizeof(tool), AISHELL_TEXT_TOOL_V1, &cmd_hello_spec,
        hello_tool_describe, hello_render
    };
    return &tool;
}
#endif
