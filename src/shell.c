#include "shell.h"          /* Dispatch API. */
#include "host_catalog.h"   /* Optional empty-host controls. */
#include "registry.h"       /* find_command. */
#include "module_runtime.h" /* Sequential lifecycle state. */
#include <stdio.h>          /* fprintf, fflush, ferror, stdout, stderr. */

int (*shell_line_executor)(char *, int *, int);
static int (*command_executor)(int, char **, int *);
static int (*loop_control)(int, char **);

/* Purpose: Set the optional shell-loop control handler.
 * Args: control returns a status, or -1 for an unrecognized control.
 * Rets: void.
 */
void shell_enable_control(int (*control)(int, char **))
{
    loop_control = control;
}

/* Purpose: Enable the new host without linking workers into the old host.
 * Args: command returns whether it handled argv and sets the status if so;
 * line handles full lines.
 * Rets: void. Notes: Configure once, on the main thread, before dispatch.
 */
void shell_enable_execution(int (*command)(int, char **, int *),
                            int (*line)(char *, int *, int))
{
    command_executor = command;
    shell_line_executor = line;
}

/* Purpose: Invoke an available module with borrowed invocation arguments.
 * Args: argc/argv are borrowed; stop receives exit intent; previous_status
 *       supplies the preceding command result.
 * Rets: Module status, 2 invalid arguments, 127 unknown command.
 */
int shell_dispatch(int argc, char **argv, int *stop, int previous_status)
{
    *stop = 0;
    if (argc < 1 || argv == NULL)
        return 2;
    for (int i = 0; i < argc; ++i)
        if (argv[i] == NULL)
            return 2;
    if (loop_control) {
        int status = loop_control(argc, argv);
        if (status >= 0)
            return status;
    }
    if (host_catalog_ready()) {
        int status = host_catalog_control(argc, argv, stop, previous_status);
        if (status >= 0)
            return status;
    }
    if (!module_runtime_is_explicit())
        module_runtime_refresh();
    if (fflush(stdout) != 0 || ferror(stdout))
        return 1;
    module_runtime_status(previous_status);
    int status;
    if (!command_executor || !command_executor(argc, argv, &status)) {
        const cmd_spec_t *spec = find_command(argv[0]);
        if (spec == NULL) {
            fprintf(stderr, "main: %s: unknown command\n", argv[0]);
            return 127;
        }
        module_runtime_legacy(1);
        status = spec->run(argc, argv);
        module_runtime_legacy(0);
    }
    *stop = module_runtime_stopped();
    if (fflush(stdout) != 0 || ferror(stdout))
        return 1;
    return status;
}

/* Purpose: Route the process-level help alias to the actual help module.
 * Args: none.
 * Rets: Module status or 127 when unavailable.
 */
int shell_help(void)
{
    char *args[] = {"help", NULL};
    int stop;
    return shell_dispatch(1, args, &stop, 0);
}

/* Purpose: Route catalog export to the help module's generated inventory.
 * Args: none.
 * Rets: Module status or 127 when unavailable.
 */
int shell_commands_json(void)
{
    char *args[] = {"help", "--json", NULL};
    int stop;
    return shell_dispatch(2, args, &stop, 0);
}