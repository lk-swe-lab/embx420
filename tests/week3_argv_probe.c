/* Summary: Report every byte of an argument vector.
 * Purpose: Check both multicall routes and manual input with one callback.
 */
#include "../src/cmd_spec.h" /* cmd_spec_t. */
#include <stdio.h>           /* printf, fwrite, stdout. */
#include <string.h>          /* strlen. */

/* Purpose: Emit the argument count and each NUL-terminated argument.
 * Args: argc is the argument count; argv contains the argument strings.
 * Rets: 7 to verify that dispatch preserves command status.
 */
static int probe_run(int argc, char **argv)
{
    static const int status = 7;
    printf("%d%c", argc, '\0');
    for (int i = 0; i < argc; ++i)
        fwrite(argv[i], 1, strlen(argv[i]) + 1, stdout);
    return status;
}

const cmd_spec_t week3_probe_spec = {"argv-probe",
                                     "Report arguments.",
                                     "Report argument bytes.",
                                     probe_run,
                                     NULL,
                                     NULL};
