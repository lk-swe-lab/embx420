#ifndef AISHELL_MODULE_ABI_H
#define AISHELL_MODULE_ABI_H
#include "cmd_spec.h" /* cmd_spec_t. */
#include "pkg_list.h" /* Optional list provider signature. */
#include <stddef.h>   /* size_t. */
#include <stdint.h>   /* uint32_t. */

#define AISHELL_ABI_V1 1u
#define AISHELL_ENTRY "aishell_module_entry_v1"
#define AISHELL_EXPORT __attribute__((visibility("default")))

/* Optional CLI install transaction. Prepare uses already validated staged
 * specs and reserves routes with their final installed provenance. Returns
 * 0 prepared, 1 restart needed, -1 rejected. Only 0 transfers a ticket.
 * Finish consumes that ticket; committed must follow the selection rename. */
typedef struct {
    int (*prepare)(const char *name, const char *version, const char *root,
                   const char *leaf, const cmd_spec_t *const *specs,
                   size_t count, void **ticket);
    void (*finish)(void *ticket, int committed);
} aishell_pkg_install_routes;

typedef struct aishell_host_v1 {
    uint32_t size;
    uint32_t version;
    void *context;
    const cmd_spec_t *(*find)(void *, const char *);
    void (*each)(void *, void (*)(const cmd_spec_t *, void *), void *);
    void (*request_exit)(void *);
    int (*previous_status)(void *);
    int (*activate)(void *, const char *, const char *, const char *const *,
                    const char *const *, size_t, int);
    void (*hide_package)(void *, const char *);
    void (*identity)(void *, const char *, const char **, const char **);
    const cmd_spec_t *(*inspect_command)(void *, const char *);
    /* Optional tail: check size before use; nonzero forbids auto-import. */
    int (*explicit_only)(void *);
    /* Optional tail: check size; a NULL provider means local fallback. */
    pkg_list_provider pkg_list;
    /* Optional explicit-host CLI selection; NULL version means remove.
     * Returns 0 committed, -1 failed. Prints only error/warning diagnostics. */
    int (*pkg_select)(const char *name, const char *version);
    /* Optional tail: check size before preparing CLI install routes. */
    const aishell_pkg_install_routes *pkg_install_routes;
    /* Optional local-only removal of one exact, inactive release. */
    int (*pkg_remove)(const char *name, const char *version);
    /* Optional tail: reject retired identity before copying or dlopen. */
    int (*pkg_retired)(const char *name, const char *version);
    /* Optional tail. 0 committed, -1 refused or failed with no change.
     * Only a main-thread, quiescent legacy run can use this service.
     * Inputs are borrowed for the call. Raw native libc calls are not safe
     * through this service: trusted modules must obey the host lifecycle. */
    int (*environment_set)(const char *name, const char *value);
} aishell_host_v1;

typedef struct aishell_module_v1 {
    uint32_t size;
    uint32_t version;
    uint32_t spec_size;
    size_t command_count;
    const cmd_spec_t *const *commands;
    void (*refresh)(void);
} aishell_module_v1;

typedef const aishell_module_v1 *(*aishell_entry_v1)(const aishell_host_v1 *);

/* Host table/context and returned descriptors are borrowed for process life.
 * Legacy run callbacks stay sequential in the parent; argv lives through run.
 * A separate optional export in execution_abi.h permits worker execution.
 * It does not change this descriptor, cmd_spec_t, or the required host prefix.
 * each callbacks must not mutate the registry. No module retains a visitor.
 * activate borrows arguments during the call and copies published identity.
 * inspect_command loads one single-command module without publication and
 * returns its borrowed spec for authoritative metadata validation, or NULL.
 * publish=0 validates; publish=1 atomically publishes the whole package.
 * Returns 0 success, 1 restart required, -1 invalid/conflict/resource error.
 * Published handles are never unloaded, even after hide_package.
 * refresh is optional and called by the host between commands, never reentrant.
 * Native code is trusted: dlopen can run constructors before ABI validation.
 */
#endif
