/* Summary: Exact installed-package selection for the host.
 * Purpose: Change persistent selection and live routing together.
 */
#ifndef HOST_PKG_SELECTION_H
#define HOST_PKG_SELECTION_H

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
pkg_selection_status host_pkg_activate_exact(pkg_selection_request request);
pkg_selection_status host_pkg_deactivate_exact(pkg_selection_request request);
#endif
