#include "module_abi.h" /* Entry descriptor and host ABI. */
#if defined(MODULE_HEADER) && defined(MODULE_SPEC)
#include MODULE_HEADER /* Generated command specification declaration. */

#ifdef MODULE_BIND
void MODULE_BIND(const aishell_host_v1 *host);
#endif
#ifdef MODULE_REFRESH
void MODULE_REFRESH(void);
#endif

/* Purpose: Bind the versioned host and return immutable module metadata.
 * Args: host borrows a process-lifetime API table.
 * Rets: Borrowed descriptor, or NULL for an incompatible host.
 */
AISHELL_EXPORT const aishell_module_v1 *
aishell_module_entry_v1(const aishell_host_v1 *host)
{
    if (host == NULL || host->size < offsetof(aishell_host_v1, explicit_only) ||
        host->version != AISHELL_ABI_V1)
        return NULL;
#ifdef MODULE_BIND
    MODULE_BIND(host);
#endif
    static const cmd_spec_t *const commands[] = {&MODULE_SPEC};
    static const aishell_module_v1 descriptor = {sizeof(aishell_module_v1),
                                                 AISHELL_ABI_V1,
                                                 sizeof(cmd_spec_t),
                                                 1,
                                                 commands,
#ifdef MODULE_REFRESH
                                                 MODULE_REFRESH
#else
                                                 NULL
#endif
    };
    return &descriptor;
}
#ifdef MODULE_EXECUTION
#include "execution_abi.h" /* Optional execution descriptor. */

/* Purpose: Advertise only a separately reviewed worker-safe callback.
 * Args: none. Rets: immutable borrowed extension descriptor.
 */
AISHELL_EXPORT const aishell_execution_v1 *aishell_execution_entry_v1(void)
{
    static const aishell_execution_v1 execution = {sizeof(aishell_execution_v1),
                                                   AISHELL_EXECUTION_V1, 1,
                                                   &MODULE_EXECUTION};
    return &execution;
}
#endif
#ifdef MODULE_FS_TOOL
#include "fs_tool_abi.h" /* Optional typed filesystem provider. */
extern const aishell_fs_tool_v1 MODULE_FS_TOOL;
/* Purpose: Return this package's explicit typed filesystem capability.
 * Args: none. Rets: Immutable borrowed provider, not a host ABI extension.
 */
AISHELL_EXPORT const aishell_fs_tool_v1 *aishell_fs_tool_entry_v1(void)
{
    return &MODULE_FS_TOOL;
}
#endif
#ifdef MODULE_LIST_FILES
/* Purpose: Export the ls provider without changing the command ABI.
 * Args: none.
 * Rets: Immutable borrowed provider descriptor.
 */
AISHELL_EXPORT const aishell_list_files_v1 *aishell_list_files_entry_v1(void)
{
    static const aishell_list_files_v1 provider = {
        sizeof(provider), AISHELL_LIST_FILES_V1, &MODULE_SPEC,
        ls_collect_dir, ls_listing_free, ls_entry_row
    };
    return &provider;
}
#endif
#endif
