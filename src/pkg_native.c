#define _GNU_SOURCE
#include "pkg_native.h"    /* Shared native lookup and install API. */
#include "pkg_inventory.h" /* pkg_native_record, pkg_native_version_valid. */
#include <errno.h>         /* errno, ENOENT. */
#include <fcntl.h>         /* AT_*, RENAME_NOREPLACE. */
#include <stdio.h>         /* snprintf, renameat2. */
#include <string.h>        /* strcmp, strcpy. */
#include <sys/stat.h>      /* mkdirat, fchmodat, fstatat, struct stat. */
#include <unistd.h>        /* close, getpid, unlinkat. */

/* Purpose: Read one exact installed native release.
 * Args: root borrows a locked store; name and version borrow tokens;
 *       record and path are outputs; errors is an optional diagnostic stream.
 * Rets: Found, absent, invalid data, or operational failure.
 * Notes: Only found transfers record ownership. Never reads selections.
 */
pkg_release_status pkg_native_lookup(const pkg_root *root, const char *name,
                                     const char *version, pkg_record *record,
                                     char path[4096], FILE *errors)
{
    *record = (pkg_record){0};
    path[0] = '\0';
    if (!pkg_name_valid(name) || !pkg_native_version_valid(version))
        return PKG_RELEASE_INVALID;

    char leaf[90];
    int n = snprintf(leaf, sizeof(leaf), "%s-%s", name, version);
    if (n < 0 || (size_t)n >= sizeof(leaf))
        return PKG_RELEASE_FAILED;

    pkg_fs_status entry;
    int fd = pkg_child_dir_checked(root->root, leaf, 0, 1, &entry);
    if (fd < 0) {
        if (entry == PKG_FS_ABSENT)
            return PKG_RELEASE_ABSENT;
        return entry == PKG_FS_INVALID ? PKG_RELEASE_INVALID
                                       : PKG_RELEASE_FAILED;
    }

    pkg_record_status status = pkg_native_record(fd, record, 1, errors);
    if (close(fd) != 0)
        status = PKG_RECORD_FAILED;
    if (status == PKG_RECORD_OK &&
        (strcmp(record->name, name) || strcmp(record->version, version)))
        status = PKG_RECORD_INVALID;
    if (status == PKG_RECORD_OK) {
        n = snprintf(path, 4096, "%s/%s", root->path, leaf);
        if (n >= 0 && n < 4096)
            return PKG_RELEASE_FOUND;
        status = PKG_RECORD_FAILED;
    }
    path[0] = '\0';
    record_free(record);
    return status == PKG_RECORD_INVALID ? PKG_RELEASE_INVALID
                                        : PKG_RELEASE_FAILED;
}

/* Purpose: Validate a native source before any store change.
 * Args: source is borrowed; record receives ownership; errors is optional.
 * Rets: Owned source descriptor on success, -1 on failure.
 */
int pkg_native_source_open(const char *source, pkg_record *record,
                           FILE *errors)
{
    *record = (pkg_record){0};
    int fd = pkg_dir_open(source);
    if (fd < 0)
        return -1;
    if (pkg_install_disjoint(fd) || pkg_native_record(fd, record, 0, errors)) {
        record_free(record);
        close(fd);
        return -1;
    }
    return fd;
}

/* Purpose: Copy and publish one immutable native release without replacement.
 * Args: root, source and record are borrowed; cli and release are optional.
 * Rets: Rejected, installed, or published with a later error.
 * Notes: The caller holds the store lock. Only owned staging is cleaned up.
 */
pkg_native_install_status pkg_native_publish(const pkg_root *root, int source,
                                             const pkg_record *record,
                                             const pkg_native_cli_hooks *cli,
                                             pkg_native_release *release)
{
    static unsigned long install_sequence;
    unsigned long *sequence = cli != NULL ? cli->sequence : &install_sequence;
    char final[90], path[4096], stage[80];
    snprintf(final, sizeof(final), "%s-%s", record->name, record->version);
    if (release != NULL) {
        *release = (pkg_native_release){0};
        int n = snprintf(path, sizeof(path), "%s/%s", root->path, final);
        if (n < 0 || (size_t)n >= sizeof(path))
            return PKG_NATIVE_REJECTED;
    }
    struct stat exists;
    if (fstatat(root->root, final, &exists, AT_SYMLINK_NOFOLLOW) == 0 ||
        errno != ENOENT)
        return PKG_NATIVE_REJECTED;
    snprintf(stage, sizeof(stage), ".tmp-%ld-%lu", (long)getpid(),
             (*sequence)++);
    if (mkdirat(root->root, stage, 0700))
        return PKG_NATIVE_REJECTED;

    int fd = -1;
    pkg_native_install_status status = PKG_NATIVE_REJECTED;
    if (fchmodat(root->root, stage, 0700, AT_SYMLINK_NOFOLLOW))
        goto done;
    fd = pkg_child_dir(root->root, stage, 0, 1);
    if (fd < 0 || stage_copy(source, fd, record))
        goto done;
    if (cli != NULL) {
        char staged_path[4096];
        int n = snprintf(staged_path, sizeof(staged_path), "%s/%s",
                         root->path, stage);
        if (n < 0 || (size_t)n >= sizeof(staged_path) ||
            cli->preflight(staged_path, root->path, final, record,
                           cli->context))
            goto done;
    }
    if (renameat2(root->root, stage, root->root, final, RENAME_NOREPLACE))
        goto done;

    if (release != NULL) {
        strcpy(release->name, record->name);
        strcpy(release->version, record->version);
        strcpy(release->path, path);
    }
    status = cli != NULL && cli->select(record, cli->context)
                 ? PKG_NATIVE_PUBLISHED_WITH_ERROR : PKG_NATIVE_INSTALLED;

done:
    if (status == PKG_NATIVE_REJECTED) {
        if (fd < 0)
            fd = pkg_child_dir(root->root, stage, 0, 1);
        if (fd < 0 || (payload_delete(fd, record) == 0 &&
                       unlink_recorded(fd, "pkg.json", 0) == 0))
            unlinkat(root->root, stage, AT_REMOVEDIR);
    }
    if (fd >= 0 && close(fd) && status == PKG_NATIVE_INSTALLED)
        status = PKG_NATIVE_PUBLISHED_WITH_ERROR;
    return status;
}

/* Purpose: Install a validated record without selecting or loading.
 * Args: fd and record are borrowed; release receives publication details.
 * Rets: Rejected, installed, or published with a later error.
 */
static pkg_native_install_status install_record(int fd,
                                              const pkg_record *record,
                                              pkg_native_release *release)
{
    pkg_root root;
    pkg_native_install_status status = PKG_NATIVE_REJECTED;
    if (pkg_root_open(&root, 1) == 0)
        status = pkg_native_publish(&root, fd, record, NULL, release);
    if (pkg_root_close(&root) && status == PKG_NATIVE_INSTALLED)
        return PKG_NATIVE_PUBLISHED_WITH_ERROR;
    return status;
}

/* Purpose: Install from an open trusted bundle without selecting or loading.
 * Args: source is borrowed; release is an output; errors is optional.
 * Rets: Rejected, installed, or published with a later error.
 */
pkg_native_install_status pkg_native_install_fd(int source,
                                                pkg_native_release *release,
                                                FILE *errors)
{
    *release = (pkg_native_release){0};
    pkg_record record = {0};
    pkg_native_install_status status = PKG_NATIVE_REJECTED;
    if (!pkg_install_disjoint(source) &&
        pkg_native_record(source, &record, 0, errors) == PKG_RECORD_OK)
        status = install_record(source, &record, release);
    record_free(&record);
    return status;
}

/* Purpose: Install without selecting, loading or consulting active state.
 * Args: source is borrowed; release is an output; errors is optional.
 * Rets: Rejected, installed, or published with a later error.
 */
pkg_native_install_status pkg_native_install(const char *source,
                                             pkg_native_release *release,
                                             FILE *errors)
{
    *release = (pkg_native_release){0};
    pkg_record record;
    int fd = pkg_native_source_open(source, &record, errors);
    if (fd < 0)
        return PKG_NATIVE_REJECTED;
    pkg_native_install_status status = install_record(fd, &record, release);
    record_free(&record);
    if (close(fd) && status == PKG_NATIVE_INSTALLED)
        return PKG_NATIVE_PUBLISHED_WITH_ERROR;
    return status;
}
