/* Summary: Declare the functions that run a single worker or executable.
 * Purpose: Let the dispatcher run one command without setting up a pipeline.
 */

#ifndef HOST_EXECUTE_H
#define HOST_EXECUTE_H
#include "execution_abi.h" /* aishell_worker_v1. */
#include <stddef.h>        /* size_t. */
void host_try_stderr_notice(const char *line, size_t len, int fifo);
int host_background_start(const char *path, char **argv);
int host_background_poll(void);
void host_background_drain(void);
int host_execute_external(const char *path, char **argv);
int host_execute_one(const aishell_worker_v1 *worker, int argc, char **argv);
#endif
