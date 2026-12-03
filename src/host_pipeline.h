/* Summary: Define the pipeline plan, its limits, and its entry points.
 * Purpose: Share the checked command stages with the code that runs them.
 */

#ifndef HOST_PIPELINE_H
#define HOST_PIPELINE_H
#include "execution_abi.h" /* aishell_worker_v1. */

enum { HOST_STAGES = 32, HOST_ARGS = 256, HOST_LINE = 65536 };
typedef struct {
    int argc;
    char *argv[HOST_ARGS + 1];
    const aishell_worker_v1 *worker;
    const char *path;
} host_command;
typedef struct {
    int count;
    const char *input_path;
    const char *output_path;
    host_command commands[HOST_STAGES];
} host_pipeline;

int host_execution_dispatch(int argc, char **argv, int *status);
int host_pipeline_line(char *line, int *stop, int previous);
int host_pipeline_execute(host_pipeline *pipeline);
#endif
