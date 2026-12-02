#include "host_pipeline.h"  /* Parsed pipeline and execution. */
#include "host_execute.h"   /* Single-stage worker/external adapter. */
#include "module_runtime.h" /* Worker and explicit-executable lookup. */
#include "registry.h"       /* find_command. */
#include "shell.h"          /* Sequential control/legacy dispatch. */
#include <ctype.h>          /* isspace. */
#include <stdio.h>          /* fputs, stderr. */
#include <string.h>         /* memset, strchr, strlen. */

/* Purpose: Parse a full line before any stage has effects.
 * Args: line is mutable; p receives pointers into line. Rets: 0 or syntax 2.
 * Notes: Adapted from the separate sidequest; that implementation is unchanged.
 */
static int parse(char *line, host_pipeline *p)
{
    memset(p, 0, sizeof(*p));
    if (strlen(line) > HOST_LINE)
        return 2;
    p->count = 1;
    char *input = line, *output = line;
    char quote = '\0';
    int word = 0;
    host_command *c = &p->commands[0];
    while (*input) {
        char byte = *input++;
        if (!quote && (isspace((unsigned char)byte) || byte == '|')) {
            if (word) {
                *output++ = '\0';
                word = 0;
            }
            if (byte == '|') {
                if (!c->argc || p->count == HOST_STAGES)
                    return 2;
                c = &p->commands[p->count++];
            }
            continue;
        }
        if (!word) {
            if (c->argc == HOST_ARGS)
                return 2;
            c->argv[c->argc++] = output;
            word = 1;
        }
        if (byte == '\\' && quote != '\'') {
            if (!*input)
                return 2;
            *output++ = *input++;
        } else if (quote && byte == quote) {
            quote = '\0';
        } else if (!quote && (byte == '\'' || byte == '"')) {
            quote = byte;
        } else if (!quote && strchr("&;<>", byte)) {
            return 2;
        } else {
            *output++ = byte;
        }
    }
    if (quote)
        return 2;
    if (word)
        *output = '\0';
    if (!c->argc) {
        if (p->count != 1)
            return 2;
        p->count = 0;
    }
    return 0;
}

/* Purpose: Select an opt-in worker or explicitly trusted executable.
 * Args: argc/argv are borrowed; status receives the result if handled.
 * Rets: 1 handled; 0 for legacy dispatch.
 */
int host_execution_dispatch(int argc, char **argv, int *status)
{
    const cmd_spec_t *spec = find_command(argv[0]);
    const aishell_worker_v1 *worker = spec ? module_runtime_worker(spec) : NULL;
    if (worker) {
        *status = host_execute_one(worker, argc, argv);
        return 1;
    }
    const char *path = module_runtime_external(argv[0]);
    if (!path)
        return 0;
    *status = host_execute_external(path, argv);
    return 1;
}

/* Purpose: Preflight every name before preparation, pipes, or stage effects.
 * Args: line is mutable; stop/previous carry loop state. Rets: last-stage
 * status.
 */
int host_pipeline_line(char *line, int *stop, int previous)
{
    host_pipeline p;
    if (parse(line, &p)) {
        fputs("aishell: pipeline syntax error\n", stderr);
        return 2;
    }
    if (!p.count)
        return previous;
    if (p.count == 1)
        return shell_dispatch(p.commands[0].argc, p.commands[0].argv, stop,
                              previous);
    for (int i = 0; i < p.count; ++i) {
        host_command *c = &p.commands[i];
        const cmd_spec_t *spec = find_command(c->argv[0]);
        c->worker = spec ? module_runtime_worker(spec) : NULL;
        c->path = module_runtime_external(c->argv[0]);
        if (c->argv[0][0] == ':' || (spec && !c->worker)) {
            fputs("aishell: state/legacy command cannot use a pipeline\n",
                  stderr);
            return 2;
        }
        if (!c->worker && !c->path) {
            fputs("aishell: unknown command in pipeline\n", stderr);
            return 127;
        }
    }
    return host_pipeline_execute(&p);
}
