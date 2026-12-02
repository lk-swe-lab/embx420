#define _POSIX_C_SOURCE 200809L
#include "shell.h"              /* Command loop and dispatch. */
#include "host_catalog.h"       /* Data-only discovery and explicit loading. */
#include "host_mcp_transport.h" /* Local MCP service. */
#include "module_runtime.h"     /* Explicit session policy. */
#include "host_pkg_list.h"      /* Native list provider registration. */
#include "host_pipeline.h"      /* New-host-only execution. */
#include <stdio.h>              /* fputs, stderr. */
#include <string.h>             /* strcmp. */
#include <fcntl.h>              /* fcntl, F_GETFD. */
#include <signal.h>             /* sigaction, sigemptyset, SIGCHLD, SIG_DFL. */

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
    int action = 0, command = argc;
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
    /* Inherited SIG_IGN would discard the statuses we collect with waitpid. */
    struct sigaction child_status = {.sa_handler = SIG_DFL};
    if (sigemptyset(&child_status.sa_mask) ||
        sigaction(SIGCHLD, &child_status, NULL)) {
        fputs("aishell: cannot set child status policy\n", stderr);
        return 1;
    }
    module_runtime_set_explicit(1);
    host_pkg_list_enable();
    shell_enable_execution(host_execution_dispatch, host_pipeline_line);
    if (host_catalog_init(catalog))
        return 1;
    /* Inventory/help do not load code, even with preceding --load flags. */
    if (action == 1 || action == 3)
        return action == 3 ? host_catalog_help() : host_catalog_list(0, 1);
    for (int i = 1; i < command && argv[i] != NULL; ++i)
        if (!strcmp(argv[i], "--load")) {
            if (host_catalog_load(argv[++i]))
                return 1;
        } else if (!strcmp(argv[i], "--external")) {
            if (module_runtime_external_add(argv[++i]))
                goto syntax;
        } else if (!strcmp(argv[i], "--catalog")) {
            ++i;
        }
    if (action == 2)
        return host_catalog_list(1, 1);
    if (command == argc) {
        shell_enable_control(host_mcp_control);
        int status = shell_loop_wait(HOST_LINE, host_mcp_wait);
        int cleanup = host_mcp_stop();
        return status ? status : cleanup;
    }
    int stop;
    return shell_dispatch(argc - command, argv + command, &stop, 0);
syntax:
    fputs("aishell: invalid host arguments; use --help\n", stderr);
    return 2;
}
