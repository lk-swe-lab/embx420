/* Summary: Exact installed-package selection for the host.
 * Purpose: Change persistent selection and live routing together.
 */
#ifndef HOST_PKG_SELECTION_H
#define HOST_PKG_SELECTION_H
#include "pkg_native.h" /* Typed owned-release removal result and policy. */

typedef struct {
    const char *name;
    const char *version;
} pkg_selection_request;

typedef enum {
    PKG_SELECTION_OK,
    PKG_SELECTION_INVALID_REQUEST,
    PKG_SELECTION_NOT_FOUND,
    PKG_SELECTION_VERSION_MISMATCH,
    PKG_SELECTION_REJECTED,
    PKG_SELECTION_RESTART_REQUIRED,
    PKG_SELECTION_IO_ERROR,
    PKG_SELECTION_COMMITTED_WITH_ERROR
} pkg_selection_status;

/* Call at the quiescent host boundary. Both fields are borrowed and required.
 * A cleanup failure after commit leaves the new selection and routes in place.
 * Native modules are trusted and stay mapped, even after deactivation. */
/* Enable the optional CLI adapter before loading pkg. */
void host_pkg_selection_enable(void);
typedef struct {
    pkg_native_install_status status;
    int restart_required;
    pkg_native_release release; /* Local paths stay private. */
} pkg_owned_install_result;
/* Host guarded owned publication; no loading or selection. */
pkg_owned_install_result host_pkg_install_owned_fd(int source);

/* Host-owned serialized uninstall. INACTIVE refuses a selected release;
 * DEACTIVATE may clear its exact selection at detach. Both retain mappings.
 * A committed result requires restart before reuse of this release identity.
 * No diagnostics are emitted and no local paths enter a remote response. */
pkg_remove_result host_pkg_uninstall_exact(pkg_selection_request request,
                                           pkg_remove_policy policy);
pkg_selection_status host_pkg_activate_exact(pkg_selection_request request);
pkg_selection_status host_pkg_deactivate_exact(pkg_selection_request request);
#endif
