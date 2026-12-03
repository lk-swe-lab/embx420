/* Summary: Run the Week 3 linked builtins.
 * Purpose: Keep manual input and direct dispatch separate from the host.
 */
#include "cmd_cd.h"  /* cmd_cd_spec. */
#include "cmd_echo.h" /* cmd_echo_spec. */
#include "cmd_pwd.h" /* cmd_pwd_spec. */
#include <stdio.h>   /* EOF, fgetc, ferror, fprintf, fputs, stdin, stderr. */
#include <string.h>  /* strchr, strcmp, strrchr. */

#ifdef AISHELL_WEEK3_TEST_PROBE
extern const cmd_spec_t week3_probe_spec;
#endif

static const cmd_spec_t *const commands[] = {
    &cmd_cd_spec,
    &cmd_echo_spec,
    &cmd_pwd_spec,
#ifdef AISHELL_WEEK3_TEST_PROBE
    &week3_probe_spec,
#endif
};

enum { LINE_MAX_BYTES = 4096, ARG_MAX_WORDS = 64 };
enum line_result { LINE_END, LINE_OK, LINE_INVALID, LINE_ERROR };

/* Purpose: Read one line, draining an invalid or overlong line to its end.
 * Args: line receives up to LINE_MAX_BYTES bytes plus a terminator.
 * Rets: Line, clean EOF, rejected input, or read error.
 */
static enum line_result read_line(char *line)
{
    int length = 0;
    int invalid = 0;
    int byte;
    while ((byte = fgetc(stdin)) != EOF && byte != '\n') {
        if (byte == 0 || length == LINE_MAX_BYTES) {
            invalid = 1;
        } else {
            line[length++] = (char)byte;
        }
    }
    if (byte == EOF && ferror(stdin))
        return LINE_ERROR;
    if (invalid)
        return LINE_INVALID;
    if (byte == EOF && length == 0)
        return LINE_END;
    line[length] = '\0';
    return LINE_OK;
}

/* Purpose: Split a line in place without interpreting shell syntax.
 * Args: line is writable; argv has ARG_MAX_WORDS + 1 entries.
 * Rets: Word count, or -1 for invalid input.
 */
static int split_line(char *line, char **argv)
{
    const char *space = " \t\r\v\f";
    int argc = 0;
    while (*line != '\0') {
        if (strchr(space, *line) != NULL) {
            ++line;
            continue;
        }
        if (argc == ARG_MAX_WORDS)
            return -1;
        argv[argc++] = line;
        do {
            if (strchr("|<>&;`'\"\\", *line) != NULL)
                return -1;
            ++line;
        } while (*line != '\0' && strchr(space, *line) == NULL);
        if (*line != '\0')
            *line++ = '\0';
    }
    argv[argc] = NULL;
    return argc;
}

/* Purpose: Select one linked command. Never search PATH.
 * Args: name is the exact command name, not a pathname.
 * Rets: Matching descriptor, or NULL if not registered.
 */
static const cmd_spec_t *lookup(const char *name)
{
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i)
        if (strcmp(name, commands[i]->name) == 0)
            return commands[i];
    return NULL;
}

/* Purpose: Dispatch a command selected by its name in argv[0].
 * Args: argc and argv hold the command and its operands.
 * Rets: Callback status, or 127 for an unknown command.
 */
static int dispatch(int argc, char **argv)
{
    const cmd_spec_t *spec = lookup(argv[0]);
    if (spec != NULL)
        return spec->run(argc, argv);
    fprintf(stderr, "mysh: unknown command: %s\n", argv[0]);
    return 127;
}

/* Purpose: Read and execute lines in this process until EOF.
 * Args: none.
 * Rets: Last nonblank line status, or 1 on input error.
 */
static int run_loop(void)
{
    char line[LINE_MAX_BYTES + 1];
    char *argv[ARG_MAX_WORDS + 1];
    int status = 0;
    for (;;) {
        enum line_result result = read_line(line);
        if (result == LINE_END)
            return status;
        if (result == LINE_ERROR) {
            fputs("mysh: cannot read input\n", stderr);
            return 1;
        }
        int argc = result == LINE_OK ? split_line(line, argv) : -1;
        if (argc < 0) {
            fputs("mysh: invalid or overlong command line\n", stderr);
            status = 2;
        } else if (argc > 0) {
            status = dispatch(argc, argv);
        }
    }
}

/* Purpose: Choose a command by basename, explicit name, or manual input.
 * Args: argc and argv are the process arguments.
 * Rets: Command or input-loop status.
 */
int main(int argc, char **argv)
{
    if (argc > 0) {
        const char *slash = strrchr(argv[0], '/');
        const char *name = slash != NULL ? slash + 1 : argv[0];
        const cmd_spec_t *spec = lookup(name);
        if (spec != NULL)
            return spec->run(argc, argv);
    }
    if (argc > 1)
        return dispatch(argc - 1, argv + 1);
    return run_loop();
}
