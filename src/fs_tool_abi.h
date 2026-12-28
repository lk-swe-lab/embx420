/* Summary: Define an optional typed filesystem package interface.
 * Purpose: Borrow pinned resources without CLI parsing or process stdio.
 */
#ifndef AISHELL_FS_TOOL_ABI_H
#define AISHELL_FS_TOOL_ABI_H
#include "cmd_spec.h" /* Command identity. */
#include <stddef.h> /* size_t. */
#include <stdint.h> /* uint32_t. */
#include <sys/stat.h> /* struct stat. */

#define AISHELL_FS_TOOL_ENTRY "aishell_fs_tool_entry_v1"
#define AISHELL_FS_TOOL_V1 1u
#define AISHELL_FS_BYTES_MAX 4096u
#define AISHELL_FS_LINES_MAX 256u

typedef enum {
    AISHELL_FS_IDENTITY = 1,
    AISHELL_FS_READ,
    AISHELL_FS_LINES,
    AISHELL_FS_STAT,
    AISHELL_FS_CREATE,
    AISHELL_FS_COPY,
    AISHELL_FS_MOVE
} aishell_fs_kind;

typedef struct {
    unsigned char data[AISHELL_FS_BYTES_MAX];
    size_t length;
    struct stat info;
    const char *type;
    int committed;
} aishell_fs_result;

/* Callbacks run sequentially at the quiescent host boundary. No stdio,
 * getopt, host mutation, pathname reopen, external process or retained FD.
 * The host validates typed inputs and lends a resource for this call only.
 * Native providers are trusted code, not an OS sandbox.
 */
typedef struct {
    uint32_t size;
    uint32_t version;
    const cmd_spec_t *command;
    const char *description;
    aishell_fs_kind kind;
    int (*run)(int resource, size_t lines, aishell_fs_result *result);
    int (*write)(int workspace, const char *path, const char *destination,
                 int source, aishell_fs_result *result);
} aishell_fs_tool_v1;

typedef const aishell_fs_tool_v1 *(*aishell_fs_tool_entry_fn)(void);
#endif
