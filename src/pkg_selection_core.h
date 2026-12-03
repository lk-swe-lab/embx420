/* Summary: Shared native package selection primitives.
 * Purpose: Use the same validation and selection writes in host and CLI.
 */
#ifndef PKG_SELECTION_CORE_H
#define PKG_SELECTION_CORE_H
#include "module_abi.h" /* aishell_host_v1, cmd_spec_t. */
#include "pkg_record.h" /* pkg_record. */

enum { PKG_COMMAND_LIMIT = 16, PKG_MODULE_PATH_LIMIT = 4096 };
typedef struct {
    size_t count;
    char storage[PKG_COMMAND_LIMIT][PKG_MODULE_PATH_LIMIT];
    const char *paths[PKG_COMMAND_LIMIT];
    const char *names[PKG_COMMAND_LIMIT];
    const cmd_spec_t *specs[PKG_COMMAND_LIMIT];
} pkg_checked_modules;

/* Returns -2 on metadata/inspection failure (legacy diagnostic), -1 on
 * another rejection, or 0. The output borrows record and module data. */
int pkg_check_modules(const aishell_host_v1 *host, const char *directory,
                      const pkg_record *record, pkg_checked_modules *out);
int pkg_selection_write(int active, const char *name, const char *version,
                        unsigned long *sequence);
#endif
