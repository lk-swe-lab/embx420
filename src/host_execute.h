#ifndef HOST_EXECUTE_H
#define HOST_EXECUTE_H
#include "execution_abi.h" /* aishell_worker_v1. */
int host_execute_external(const char *path, char **argv);
int host_execute_one(const aishell_worker_v1 *worker, int argc, char **argv);
#endif
