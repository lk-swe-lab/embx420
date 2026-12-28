#define _POSIX_C_SOURCE 200809L
#include "shell.h"              /* Command loop and dispatch. */
#include "host_catalog.h"       /* Data-only discovery and explicit loading. */
#include "host_mcp_transport.h" /* Local MCP service. */
#include "host_nl.h"             /* Optional laptop proposals. */
#include "module_runtime.h"     /* Explicit session policy. */
#include "host_environment.h"   /* host_environment_start. */
#include "host_pkg_list.h"      /* Native list provider registration. */
#include "host_pkg_selection.h" /* CLI selection provider registration. */
#include "host_pipeline.h"      /* New-host-only execution. */
#include "host_execute.h"       /* Background collection and shutdown. */
#include <stdio.h>              /* fputs, stderr. */
#include <string.h>             /* strcmp. */
#include <fcntl.h>              /* fcntl, F_GETFD. */
#include <signal.h>             /* sigaction, sigemptyset, SIGCHLD, SIG_DFL. */
#include <stdlib.h>             /* atexit. */
#include <unistd.h>             /* getpid, pid_t. */

static pid_t cleanup_owner;

/* Purpose: Clean up if normal process exit bypasses the loop return.
 * Args: none. Rets: void; preserve the process exit status.
 */
static void cleanup_mcp_at_exit(void)
{
    if (cleanup_owner == getpid())
        (void)host_mcp_stop();
}

/* Purpose: Start an empty host and apply only explicit session selections.
 * Args: argc/argv borrow process arguments.
 * Rets: Command status; 1 initialization/load failure; 2 invalid syntax.
 */
int main(int argc, char **argv)
{
    for (int fd = 0; fd < 3; ++fd)
        if (fcntl(fd, F_GETFD) < 0)
            goto syntax;
    const char *catalog = NULL;
    char *mcp_run = NULL, *mcp_workspace = NULL;
    char *mcp_start = "start";
    int action = 0, command = argc, no_mcp = 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--catalog") || !strcmp(argv[i], "--load") ||
            !strcmp(argv[i], "--external")) {
            if (++i == argc)
                goto syntax;
            if (!strcmp(argv[i - 1], "--catalog")) {
                if (catalog != NULL)
                    goto syntax;
                catalog = argv[i];
            }
        } else if (!strcmp(argv[i], "--mcp-start") ||
                   !strcmp(argv[i], "--mcp-start-files")) {
            mcp_start = !strcmp(argv[i], "--mcp-start-files") ?
                        "start-files" : "start";
            if (mcp_run || argc - i < 3)
                goto syntax;
            mcp_run = argv[++i];
            mcp_workspace = argv[++i];
        } else if (!strcmp(argv[i], "--no-mcp")) {
            no_mcp = 1;
        } else if (!strcmp(argv[i], "--available-json") ||
                   !strcmp(argv[i], "--loaded-json") ||
                   !strcmp(argv[i], "--help")) {
            if (action)
                goto syntax;
            action = !strcmp(argv[i], "--help")             ? 3
                     : !strcmp(argv[i], "--available-json") ? 1
                                                            : 2;
        } else {
            command = i;
            break;
        }
    }
    if (action && command != argc)
        goto syntax;
    if (mcp_run && (action || command != argc))
        goto syntax;
    /* Inherited SIG_IGN would discard the statuses we collect with waitpid. */
    struct sigaction child_status = {.sa_handler = SIG_DFL};
    if (sigemptyset(&child_status.sa_mask) ||
        sigaction(SIGCHLD, &child_status, NULL)) {
        fputs("aishell: cannot set child status policy\n", stderr);
        return 1;
    }
    module_runtime_set_explicit(1);
    host_environment_start();
    host_pkg_list_enable();
    host_pkg_selection_enable();
    shell_enable_execution(host_execution_dispatch, host_pipeline_line);
    if (host_catalog_init(catalog))
        return 1;
    /* Inventory/help do not load code, even with preceding --load flags. */
    if (action == 1 || action == 3)
        return action == 3 ? host_catalog_help() : host_catalog_list(0, 1);
    for (int i = 1; i < command && argv[i] != NULL; ++i)
        if (!strcmp(argv[i], "--load")) {
            int stop = 0;
            char *load[] = {"pkg", "load", argv[++i]};
            if (host_catalog_control(3, load, &stop, 0))
                return 1;
        } else if (!strcmp(argv[i], "--external")) {
            if (module_runtime_external_add(argv[++i]))
                goto syntax;
        } else if (!strcmp(argv[i], "--catalog")) {
            ++i;
        } else if (!strcmp(argv[i], "--mcp-start") ||
                   !strcmp(argv[i], "--mcp-start-files")) {
            i += 2;
        }
    if (action == 2)
        return host_catalog_list(1, 1);
    if (command == argc) {
        if (atexit(cleanup_mcp_at_exit)) {
            fputs("aishell: cannot register MCP cleanup\n", stderr);
            return 1;
        }
        cleanup_owner = getpid();
        shell_enable_control(host_mcp_control);
        host_mcp_input_tick(host_background_poll);
        if (mcp_run) {
            char *control[] = {"mcp", mcp_start, mcp_run, mcp_workspace};
            if (host_mcp_control(4, control))
                return 1;
        } else if (!no_mcp) {
            host_mcp_start_default();
        }
#ifdef AISHELL_HAS_NL
        int status = shell_loop_propose(HOST_LINE, host_mcp_wait, host_nl_input);
#else
        int status = shell_loop_wait(HOST_LINE, host_mcp_wait);
#endif
        int cleanup = host_mcp_stop();
        cleanup_owner = 0;
        host_background_drain();
        return status ? status : cleanup;
    }
    int stop;
    return shell_dispatch(argc - command, argv + command, &stop, 0);
syntax:
    fputs("aishell: invalid host arguments; use --help\n", stderr);
    return 2;
}
