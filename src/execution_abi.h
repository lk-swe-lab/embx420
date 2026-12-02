#ifndef AISHELL_EXECUTION_ABI_H
#define AISHELL_EXECUTION_ABI_H
#include <stddef.h> /* size_t. */
#include <stdint.h> /* uint32_t. */

#define AISHELL_EXECUTION_V1 1u
#define AISHELL_EXECUTION_ENTRY "aishell_execution_entry_v1"

/* Separate opt-in export. The required ABI-v1 descriptor does not change.
 * prepare and destroy run sequentially on the main thread. prepare must not
 * perform command effects, change host state, or retain argv after destroy.
 * A failed prepare must leave *state NULL. The host does not call run on it.
 * run executes on a worker. It must not use process stdio, getopt, host state
 * callbacks, signals, or descriptor redirection. All invocation state is local.
 * Descriptors are borrowed through run only; never close them or change flags.
 * The host keeps registry and modules fixed until all workers have joined.
 * The host makes pipe/device stage endpoints nonblocking. A worker must poll
 * cancel_fd with each I/O wait and check cancelled before and after each wait.
 * Cancellation is sticky. Return promptly, releasing only worker-owned data.
 * Never use pthread_cancel. The host wrapper closes its own fds before exit.
 * Native code remains trusted. This is a cooperation contract, not isolation.
 */
typedef struct aishell_stage_v1 {
    uint32_t size;
    uint32_t version;
    int input;
    int output;
    int error;
    int cancel_fd;
    void *context;
    int (*cancelled)(void *);
} aishell_stage_v1;

typedef struct aishell_worker_v1 {
    uint32_t size;
    const char *name;
    int (*prepare)(int, char **, void **);
    int (*run)(void *, const aishell_stage_v1 *);
    void (*destroy)(void *);
} aishell_worker_v1;

typedef struct aishell_execution_v1 {
    uint32_t size;
    uint32_t version;
    size_t count;
    const aishell_worker_v1 *commands;
} aishell_execution_v1;

typedef const aishell_execution_v1 *(*aishell_execution_entry_fn)(void);
#endif
