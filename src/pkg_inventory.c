#define _POSIX_C_SOURCE 200809L
#include "pkg_inventory.h" /* Native inventory, records and typed rows. */
#include "pkg_fs.h"        /* Borrowed directory and lock operations. */
#include <dirent.h>        /* DIR, fdopendir, readdir, closedir. */
#include <errno.h>         /* errno. */
#include <fcntl.h>         /* openat, O_RDONLY, O_DIRECTORY, O_CLOEXEC. */
#include <stdlib.h>        /* free. */
#include <string.h>        /* strlen, strcmp, memchr. */
#include <unistd.h>        /* close, geteuid. */

/* Purpose: Report a diagnostic only when requested.
 * Args: errors is optional; message is borrowed.
 * Rets: -1.
 */
static int diagnose(FILE *errors, const char *message)
{
    if (errors)
        fprintf(errors, "pkg: %s\n", message);
    return -1;
}

/* Purpose: Check bounded decimal version syntax before constructing paths.
 * Args: value borrows a version token.
 * Rets: Nonzero if valid.
 */
int pkg_native_version_valid(const char *value)
{
    if (value == NULL || strlen(value) > 17)
        return 0;
    for (int part = 0; part < 3; ++part) {
        if (*value < '0' || *value > '9' ||
            (*value == '0' && value[1] >= '0' && value[1] <= '9'))
            return 0;
        unsigned int number = 0;
        while (*value >= '0' && *value <= '9') {
            number = number * 10 + (unsigned int)(*value++ - '0');
            if (number > 65535)
                return 0;
        }
        if (part < 2 && *value++ != '.')
            return 0;
    }
    return *value == '\0';
}

/* Purpose: Read schema-2/3 native packages using shared validators.
 * Args: fd borrows package directory; record receives ownership; managed
 *       selects installed ownership checks; errors and budget are optional.
 * Rets: Valid, invalid (including schema 1), or operational failure.
 */
static pkg_record_status native_record(int fd, pkg_record *record, int managed,
                                       FILE *errors, pkg_scan_budget *budget)
{
    pkg_record_status status = record_read_budget(fd, record, 0, managed,
                                                  budget);
    if (status != PKG_RECORD_OK)
        return status;
    const pj_value *schema = pj_get(record->manifest, "schema_version");
    if (schema == NULL ||
        (strcmp(schema->text, "2") && strcmp(schema->text, "3"))) {
        diagnose(errors, "executable-only schema-1 packages are unsupported; "
                         "rebuild as schema-2 shared modules");
        return PKG_RECORD_INVALID;
    }
    return PKG_RECORD_OK;
}

/* Purpose: Read a native record with legacy per-record limits only.
 * Args: fd is borrowed; record receives ownership; managed selects installed
 *       ownership checks; errors is optional.
 * Rets: Valid, invalid or operational failure.
 */
pkg_record_status pkg_native_record(int fd, pkg_record *record, int managed,
                                    FILE *errors)
{
    return native_record(fd, record, managed, errors, NULL);
}

/* Purpose: Read a safe active-selection file with exact version contents.
 * Args: active is borrowed; name is validated; output receives owned text;
 *       budget is optional.
 * Rets: Present, absent, invalid data or operational failure.
 */
static pkg_selection_read_status selection_read(int active, const char *name,
                                           char **output,
                                           pkg_scan_budget *budget)
{
    size_t length = 0;
    struct stat info;
    pkg_fs_status status;
    *output = pkg_read_file_checked(active, name, 24, &length, &info, &status,
                                    budget);
    if (*output == NULL) {
        if (status == PKG_FS_ABSENT)
            return PKG_SELECTION_ABSENT;
        return status == PKG_FS_INVALID ? PKG_SELECTION_INVALID
                                        : PKG_SELECTION_FAILED;
    }
    if (info.st_uid != geteuid() || (info.st_mode & 0022) != 0 ||
        memchr(*output, 0, length) || !pkg_native_version_valid(*output)) {
        free(*output);
        *output = NULL;
        return PKG_SELECTION_INVALID;
    }
    return PKG_SELECTION_PRESENT;
}

/* Purpose: Read an active selection using the legacy per-file limits only.
 * Args: active is borrowed; name is validated; output receives owned text.
 * Rets: Present, absent, invalid data or operational failure.
 */
pkg_selection_read_status pkg_selection_read(int active, const char *name,
                                        char **output)
{
    return selection_read(active, name, output, NULL);
}

/* Purpose: Visit validated releases in store order.
 * Args: name is an optional exact filter; sink borrows each row/record.
 *       context is passed to sink; errors is NULL for strict structured calls
 *       or a CLI diagnostic stream for best-effort reads. Non-NULL budget
 *       selects strict reads and requires a pre-existing lock.
 * Rets: 0 success, -1 store, scan, sink or no-match failure.
 */
int pkg_inventory_walk_budget(const char *name, pkg_inventory_sink sink,
                              void *context, FILE *errors,
                              pkg_scan_budget *budget)
{
    pkg_root root;
    int opened = budget ? pkg_root_open_existing(&root)
                        : pkg_root_open(&root, 0);
    if (opened == 1)
        return name == NULL ? 0 : diagnose(errors, "package not found");
    if (opened)
        return diagnose(errors, "store unavailable");
    int strict = budget != NULL || errors == NULL;
    pkg_fs_status path;
    int active = pkg_child_dir_checked(root.root, ".active", 0, 1, &path);
    if (strict && path == PKG_FS_FAILED) {
        pkg_root_close(&root);
        return -1;
    }
    int copy = openat(root.root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = copy < 0 ? NULL : fdopendir(copy);
    int found = 0, stopped = 0;
    int scan_failed = dir == NULL;
    if (dir != NULL) {
        for (;;) {
            errno = 0;
            struct dirent *entry = readdir(dir);
            if (entry == NULL) {
                if (errno != 0)
                    scan_failed = 1;
                break;
            }
            if (budget && pkg_scan_take(budget, &budget->root_entries, 1)) {
                scan_failed = 1;
                break;
            }
            if (entry->d_name[0] == '.')
                continue;
            int fd = pkg_child_dir_checked(root.root, entry->d_name, 0, 1,
                                           &path);
            if (fd < 0) {
                if (strict && path == PKG_FS_FAILED) {
                    scan_failed = 1;
                    break;
                }
                continue;
            }
            pkg_record record = {0};
            pkg_record_status read = native_record(fd, &record, 1, errors,
                                                   budget);
            if (strict && read == PKG_RECORD_FAILED)
                scan_failed = 1;
            if (read == PKG_RECORD_OK &&
                (name == NULL || !strcmp(name, record.name))) {
                char expected[90];
                snprintf(expected, sizeof(expected), "%s-%s", record.name,
                         record.version);
                if (!strcmp(expected, entry->d_name)) {
                    char *selected = NULL;
                    pkg_selection_read_status state = PKG_SELECTION_ABSENT;
                    if (budget && pkg_scan_take(budget, &budget->rows, 1)) {
                        scan_failed = 1;
                    } else if (active >= 0) {
                        state = selection_read(active, record.name, &selected,
                                               budget);
                    }
                    if (strict && state == PKG_SELECTION_FAILED)
                        scan_failed = 1;
                    if (!strict || !scan_failed) {
                        pkg_list_row row = {record.name, record.version,
                                            PKG_RETAINED};
                        if (state == PKG_SELECTION_PRESENT &&
                            !strcmp(selected, record.version))
                            row.selection = PKG_ACTIVE;
                        found = 1;
                        stopped = sink(&row, &record, context);
                    }
                    free(selected);
                }
            }
            if (close(fd))
                scan_failed = 1;
            record_free(&record);
            if (stopped || (strict && scan_failed))
                break;
        }
        if (closedir(dir))
            scan_failed = 1;
    } else if (copy >= 0) {
        close(copy);
    }
    if (active >= 0 && close(active))
        scan_failed = 1;
    int status = pkg_root_close(&root);
    if (stopped)
        return -1;
    if (scan_failed || status)
        return diagnose(errors, "inventory scan failed");
    if (name != NULL && !found)
        return diagnose(errors, "package not found or invalid state");
    return 0;
}

/* Purpose: Walk the inventory with the legacy per-record limits only.
 * Args: name is an optional filter; sink and context receive borrowed rows;
 *       errors is optional.
 * Rets: 0 success, -1 failure.
 */
int pkg_inventory_walk(const char *name, pkg_inventory_sink sink, void *context,
                       FILE *errors)
{
    return pkg_inventory_walk_budget(name, sink, context, errors, NULL);
}
