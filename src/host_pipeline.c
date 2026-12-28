/* Summary: Parse a shell line and check each pipeline stage before launch.
 * Purpose: Route single commands and reject invalid pipelines before they run.
 */

#define _POSIX_C_SOURCE 200809L
#include "host_pipeline.h"  /* Parsed pipeline and execution. */
#include "host_execute.h"   /* Single-stage worker/external adapter. */
#include "module_runtime.h" /* Worker and explicit-executable lookup. */
#include "registry.h"       /* find_command. */
#include "shell.h"          /* Sequential control/legacy dispatch. */
#include "host_catalog.h"   /* Parent-only command recognition. */
#include "Parser.h"         /* psInput, AST types, free_Input. */
#include <stdio.h>         /* fputs, fprintf, fflush, ferror, stdout, stderr. */

/* Purpose: Decode a word accepted by the generated lexer in place.
 * Args: word is owned by the AST.
 * Rets: The same pointer, with escapes and quote delimiters removed.
 */
static char *decode_word(char *word)
{
    char quote = '\0';
    char *out = word;
    for (const char *in = word; *in; ++in) {
        char byte = *in;
        if (byte == '\\' && quote != '\'') {
            *out++ = *++in;
        } else if (byte == quote) {
            quote = '\0';
        } else if (!quote && (byte == '\'' || byte == '"')) {
            quote = byte;
        } else {
            *out++ = byte;
        }
    }
    *out = '\0';
    return word;
}

/* Purpose: Convert the generated tree to the existing execution plan.
 * Args: input owns the tree; p receives arguments that borrow its strings.
 * Rets: 0 on success; 2 for bad redirection placement or excess size.
 */
static int adapt_input(Input input, host_pipeline *p)
{
    if (input->kind == is_Blank)
        return 0;
    for (Pipeline node = input->u.lastFG_.pipeline_; node;) {
        if (p->count == HOST_STAGES)
            return 2;
        Command cmd;
        if (node->kind == is_Pipe) {
            cmd = node->u.pipe_.command_;
            node = node->u.pipe_.pipeline_;
        } else {
            cmd = node->u.single_.command_;
            node = NULL;
        }
        ListWord args;
        char *name;
        if (cmd->kind == is_CmdIn) {
            if (p->count != 0)
                return 2;
            p->input_path = decode_word(cmd->u.cmdIn_.word_2);
            name = cmd->u.cmdIn_.word_1;
            args = cmd->u.cmdIn_.listword_;
        } else if (cmd->kind == is_CmdOut) {
            if (node)
                return 2;
            p->output_path = decode_word(cmd->u.cmdOut_.word_2);
            name = cmd->u.cmdOut_.word_1;
            args = cmd->u.cmdOut_.listword_;
        } else {
            name = cmd->u.cmd_.word_;
            args = cmd->u.cmd_.listword_;
        }
        host_command *stage = &p->commands[p->count++];
        stage->argv[stage->argc++] = decode_word(name);
        for (ListWord arg = args; arg; arg = arg->listword_) {
            if (stage->argc == HOST_ARGS)
                return 2;
            stage->argv[stage->argc++] = decode_word(arg->word_);
        }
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

/* Purpose: Preflight all stages before preparation, pipes, or stage effects.
 * Args: p borrows AST strings; stop/previous carry loop state.
 * Rets: Last-stage status.
 */
static int execute_plan(host_pipeline *p, int *stop, int previous)
{
    if (!p->count)
        return previous;
    if (p->count == 1 && !p->input_path && !p->output_path)
        return shell_dispatch(p->commands[0].argc, p->commands[0].argv,
                              stop, previous);
    for (int i = 0; i < p->count; ++i) {
        host_command *c = &p->commands[i];
        const cmd_spec_t *spec = find_command(c->argv[0]);
        c->worker = spec ? module_runtime_worker(spec) : NULL;
        c->path = module_runtime_external(c->argv[0]);
        if (host_catalog_is_control(c->argc, c->argv) || (spec && !c->worker)) {
            if (p->count == 1)
                fprintf(stderr, "aishell: state/legacy command cannot "
                        "redirect %s\n", p->output_path ? "output" : "input");
            else
                fputs("aishell: state/legacy command cannot use a pipeline\n",
                      stderr);
            return 2;
        }
        if (!c->worker && !c->path) {
            if (p->count == 1)
                fprintf(stderr, "main: %s: unknown command\n", c->argv[0]);
            else
                fputs("aishell: unknown command in pipeline\n", stderr);
            return 127;
        }
    }
    if (p->count == 1 && !p->output_path &&
        (fflush(stdout) != 0 || ferror(stdout)))
        return 1;
    return host_pipeline_execute(p);
}

/* Purpose: Decode and start one explicitly registered background command.
 * Args: input owns the background command AST.
 * Rets: Launch status, 2 for invalid syntax/route, 127 for unknown command.
 */
static int execute_background(Input input)
{
    char *argv[HOST_ARGS + 1] = {decode_word(input->u.lastBG_.word_)};
    int argc = 1;
    for (ListWord arg = input->u.lastBG_.listword_; arg; arg = arg->listword_) {
        if (argc == HOST_ARGS) {
            fputs("aishell: pipeline syntax error\n", stderr);
            return 2;
        }
        argv[argc++] = decode_word(arg->word_);
    }
    if (host_catalog_is_control(argc, argv) || find_command(argv[0])) {
        fputs("aishell: background requires an external command\n", stderr);
        return 2;
    }
    const char *path = module_runtime_external(argv[0]);
    if (!path) {
        fprintf(stderr, "main: %s: unknown command\n", argv[0]);
        return 127;
    }
    return host_background_start(path, argv);
}

/* Purpose: Parse one complete line and run the checked plan.
 * Args: line is a NUL-terminated command; stop/previous carry loop state.
 * Rets: Last-stage status, or 2 on syntax error.
 * Notes: Keep the AST alive through synchronous dispatch and worker joins.
 */
int host_pipeline_line(char *line, int *stop, int previous)
{
    host_pipeline p = {0};
    Input input = psInput(line);
    int status = 2;
    if (input && input->kind == is_LastBG)
        status = execute_background(input);
    else if (input && !adapt_input(input, &p))
        status = execute_plan(&p, stop, previous);
    else
        fputs("aishell: pipeline syntax error\n", stderr);
    if (input)
        free_Input(input);
    return status;
}
