/* Summary: Commit exact installed-package selection and live routing.
 * Purpose: Give host callers typed results without requiring the pkg module.
 */
#define _GNU_SOURCE
#include "host_pkg_selection.h" /* Requests and statuses. */
#include "host_catalog.h"       /* host_catalog_protects. */
#include "module_runtime.h"     /* Registry preparation and publication. */
#include "pkg_inventory.h"      /* Native tokens and selection reads. */
#include "pkg_native.h"         /* Exact retained-release lookup. */
#include "pkg_selection_core.h" /* Module checks and selection writes. */
#include <stdio.h>              /* asprintf, fputs, fprintf, stderr. */
#include <stdlib.h>             /* calloc, free. */
#include <string.h>             /* strcmp. */
#include <unistd.h>             /* close. */

/* Purpose: Translate exact lookup results without adapting CLI diagnostics.
 * Args: release reports the locked lookup outcome. Rets: Selection status.
 */
static pkg_selection_status lookup_status(pkg_release_status release)
{
    switch (release) {
    case PKG_RELEASE_FOUND: return PKG_SELECTION_OK;
    case PKG_RELEASE_ABSENT: return PKG_SELECTION_NOT_FOUND;
    case PKG_RELEASE_INVALID: return PKG_SELECTION_REJECTED;
    case PKG_RELEASE_FAILED: return PKG_SELECTION_IO_ERROR;
    }
    return PKG_SELECTION_IO_ERROR;
}

/* Purpose: Release the store after publishing or discarding prepared routes.
 * Args: root, active and change are owned; result describes disk commit.
 * Rets: Result, or cleanup failure distinguished by commit state.
 */
static pkg_selection_status finish(pkg_root *root, int active,
                                   module_package_change *change,
                                   pkg_selection_status result)
{
    module_runtime_finish_package(change, result == PKG_SELECTION_OK);
    int failed = active >= 0 && close(active) != 0;
    if (pkg_root_close(root) != 0 || failed)
        return result == PKG_SELECTION_OK ? PKG_SELECTION_COMMITTED_WITH_ERROR
                                         : PKG_SELECTION_IO_ERROR;
    return result;
}

/* Purpose: Select a release with strict API or pending-replacement CLI policy.
 * Args: request borrows tokens; unavailable enables CLI policy and reports
 *       failure to open the store.
 * Rets: Typed selection result. Only committed results change live routes.
 */
static pkg_selection_status activate(pkg_selection_request request,
                                     int *unavailable)
{
    static unsigned long sequence;
    if (!pkg_name_valid(request.name) ||
        !pkg_native_version_valid(request.version))
        return PKG_SELECTION_INVALID_REQUEST;
    pkg_root root;
    int opened = unavailable ? pkg_root_open(&root, 0) :
                       pkg_root_open_existing(&root);
    if (opened != 0 && unavailable)
        *unavailable = 1;
    if (opened != 0)
        return opened > 0 ? PKG_SELECTION_NOT_FOUND : PKG_SELECTION_IO_ERROR;

    int active = -1, pending = 0;
    pkg_selection_status result;
    pkg_record record = {0};
    char path[4096];
    module_package_change change = {0};
    pkg_release_status release = pkg_native_lookup(&root, request.name,
                                      request.version, &record, path,
                                      unavailable ? stderr : NULL);
    result = lookup_status(release);
    if (result != PKG_SELECTION_OK)
        goto done;
    pending = module_runtime_package_restart(request.name, request.version,
                                             path, MODULE_ROUTE_INSTALLED);
    if (pending && !unavailable) {
        result = PKG_SELECTION_RESTART_REQUIRED;
        goto done;
    }
    aishell_host_v1 host = *module_runtime_api();
    if (!unavailable)
        host.inspect_command = module_runtime_inspect_quiet;
    pkg_checked_modules modules;
    result = PKG_SELECTION_REJECTED;
    int checked = pkg_check_modules(&host, path, &record, &modules);
    if (checked != 0) {
        if (unavailable && checked == -2)
            fputs("pkg: module metadata differs from authoritative spec\n",
                  stderr);
        goto done;
    }
    for (size_t i = 0; i < modules.count; ++i)
        if (strcmp(modules.specs[i]->name, modules.names[i]))
            goto done;
    int prepared = pending ?
        host.activate(host.context, request.name, request.version,
                      modules.paths, modules.names, modules.count, 0) :
        module_runtime_prepare_exact(&change, request.name, request.version,
                                     modules.paths, modules.specs,
                                     modules.count, MODULE_ROUTE_INSTALLED);
    if (prepared != 0) {
        if (prepared > 0)
            result = PKG_SELECTION_RESTART_REQUIRED;
        goto done;
    }
    pkg_fs_status state;
    active = pkg_child_dir_checked(root.root, ".active", 1, 1, &state);
    if (active < 0) {
        result = state == PKG_FS_INVALID ? PKG_SELECTION_REJECTED :
                                          PKG_SELECTION_IO_ERROR;
        goto done;
    }
    result = pkg_selection_write(active, request.name, request.version,
                                 &sequence) == 0 ? PKG_SELECTION_OK :
                                                   PKG_SELECTION_IO_ERROR;

done:
    record_free(&record);
    result = finish(&root, active, &change, result);
    if (pending && result == PKG_SELECTION_OK)
        fprintf(stderr, "pkg: %s selection changed; restart required "
                        "to load %s\n", request.name, request.version);
    return result;
}

/* Purpose: Clear an exact selection or the CLI's current selection.
 * Args: request borrows tokens; unavailable enables CLI policy and reports
 *       failure to open the store.
 * Rets: Typed result; missing or different selections stay unchanged.
 */
static pkg_selection_status deactivate(pkg_selection_request request,
                                       int *unavailable)
{
    if (!pkg_name_valid(request.name) ||
        (!unavailable && !pkg_native_version_valid(request.version)))
        return PKG_SELECTION_INVALID_REQUEST;
    pkg_root root;
    int opened = unavailable ? pkg_root_open(&root, 0) :
                       pkg_root_open_existing(&root);
    if (opened != 0 && unavailable)
        *unavailable = 1;
    if (opened != 0)
        return opened > 0 ? PKG_SELECTION_NOT_FOUND : PKG_SELECTION_IO_ERROR;

    module_package_change change = {0};
    pkg_fs_status state;
    int active = pkg_child_dir_checked(root.root, ".active", 0, 1, &state);
    pkg_selection_status result = PKG_SELECTION_IO_ERROR;
    if (active < 0) {
        if (state == PKG_FS_ABSENT)
            result = PKG_SELECTION_NOT_FOUND;
        else if (state == PKG_FS_INVALID)
            result = PKG_SELECTION_REJECTED;
        goto done;
    }
    char *selected = NULL;
    pkg_selection_read_status selection = pkg_selection_read(active, request.name,
                                                        &selected);
    if (selection != PKG_SELECTION_PRESENT) {
        if (selection == PKG_SELECTION_ABSENT)
            result = PKG_SELECTION_NOT_FOUND;
        else if (selection == PKG_SELECTION_INVALID)
            result = PKG_SELECTION_REJECTED;
        goto done;
    }
    int mismatch = !unavailable && strcmp(selected, request.version);
    free(selected);
    if (mismatch) {
        result = PKG_SELECTION_VERSION_MISMATCH;
        goto done;
    }
    int prepared;
    if (unavailable) {
        prepared = module_runtime_prepare_hide_installed(&change, request.name,
                                                         root.path);
    } else {
        char path[4096];
        pkg_record record = {0};
        result = lookup_status(pkg_native_lookup(&root, request.name,
                               request.version, &record, path, NULL));
        record_free(&record);
        if (result != PKG_SELECTION_OK)
            goto done;
        prepared = module_runtime_prepare_hide_exact(&change, request.name,
                                                     request.version, path);
    }
    if (prepared != 0)
        result = prepared > 0 ? PKG_SELECTION_VERSION_MISMATCH :
                               PKG_SELECTION_REJECTED;
    else
        result = pkg_selection_write(active, request.name, NULL, NULL) == 0 ?
                 PKG_SELECTION_OK : PKG_SELECTION_IO_ERROR;
done:
    return finish(&root, active, &change, result);
}

/* Purpose: Select and publish an exact release without CLI policy.
 * Args: request borrows name and version tokens.
 * Rets: Typed result, without diagnostic output.
 */
pkg_selection_status host_pkg_activate_exact(pkg_selection_request request)
{
    return activate(request, NULL);
}

/* Purpose: Remove exactly the selected version without CLI policy.
 * Args: request borrows name and version tokens.
 * Rets: Typed result, without diagnostic output.
 */
pkg_selection_status host_pkg_deactivate_exact(pkg_selection_request request)
{
    return deactivate(request, NULL);
}

/* Purpose: Adapt CLI policy and diagnostics to the locked transaction.
 * Args: name is borrowed; a NULL version requests unversioned remove.
 * Rets: 0 on success, -1 on rejection or I/O error.
 */
static int select_cli(const char *name, const char *version)
{
    pkg_selection_request request = {name, version};
    int unavailable = 0;
    pkg_selection_status result = version ? activate(request, &unavailable) :
                                            deactivate(request, &unavailable);
    if (result == PKG_SELECTION_OK)
        return 0;
    fputs(unavailable ? "pkg: package store unavailable\n" :
          result == PKG_SELECTION_COMMITTED_WITH_ERROR ?
          "pkg: selection committed; close failed; inspect pkg info "
          "before retry\n" :
          "pkg: selection rejected: missing/unsafe/conflicting release\n",
          stderr);
    return -1;
}

/* Purpose: Reserve installed routes while the staged modules are pinned.
 * Args: identity, path components and specs are borrowed; ticket is output.
 * Rets: 0 prepared, 1 restart needed, -1 rejected.
 */
static int prepare_install(const char *name, const char *version,
                           const char *root, const char *leaf,
                           const cmd_spec_t *const *specs, size_t count,
                           void **ticket)
{
    char *directory;
    if (count == 0 || count > 16 ||
        asprintf(&directory, "%s/%s", root, leaf) < 0)
        return -1;
    int result = module_runtime_package_restart(name, version, directory,
                                                MODULE_ROUTE_INSTALLED);
    if (result) {
        free(directory);
        return result;
    }
    char *storage[16];
    const char *paths[16];
    size_t i = 0;
    while (i < count && asprintf(&storage[i], "%s/lib/%s.so", directory,
                                 specs[i]->name) >= 0) {
        paths[i] = storage[i];
        ++i;
    }
    module_package_change *change = i == count ? calloc(1, sizeof(*change)) :
                                                 NULL;
    result = change ? module_runtime_prepare_exact(change, name, version,
                                                  paths, specs, count,
                                                  MODULE_ROUTE_INSTALLED) : -1;
    if (result == 0)
        *ticket = change;
    else
        free(change);
    while (i > 0)
        free(storage[--i]);
    free(directory);
    return result;
}

/* Purpose: Publish or discard the prepared CLI install routes.
 * Args: ticket is owned; committed reflects the selection rename. Rets: void.
 */
static void finish_install(void *ticket, int committed)
{
    module_runtime_finish_package(ticket, committed);
    free(ticket);
}

/* Purpose: Remove an exact release without changing selection or routes.
 * Args: name and version borrow tokens. Rets: 0 removed, -1 failed.
 */
static int remove_cli(const char *name, const char *version)
{
    if (module_runtime_package_mapped(name, version)) {
        fputs("pkg: release mapped in this shell; use a fresh shell\n", stderr);
        return -1;
    }
    return pkg_native_remove(name, version, host_catalog_protects, stderr);
}

/* Purpose: Enable local package adapters in the explicit host.
 * Args: none.
 * Rets: void.
 */
void host_pkg_selection_enable(void)
{
    static const aishell_pkg_install_routes install = {
        prepare_install, finish_install
    };
    module_runtime_set_pkg_select(select_cli);
    module_runtime_set_pkg_install(&install);
    module_runtime_set_pkg_remove(remove_cli);
}
