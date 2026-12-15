#define _GNU_SOURCE
#include "pkg_native.h"    /* Shared native lookup and install API. */
#include "linux_portability.h" /* Atomic renameat2 on uClibc. */
#include "pkg_inventory.h" /* pkg_native_record, pkg_native_version_valid. */
#include <errno.h>         /* errno, ENOENT. */
#include <fcntl.h>         /* AT_*, RENAME_NOREPLACE. */
#include <inttypes.h>      /* uint64_t. */
#include <linux/openat2.h> /* struct open_how, RESOLVE_*. */
#include <openssl/evp.h>  /* EVP SHA-256 digest API. */
#include <stdio.h>         /* snprintf, renameat2. */
#include <stdlib.h>        /* malloc, free, qsort. */
#include <string.h>        /* strcmp, strcpy, strlen, memchr, memcmp. */
#include <sys/stat.h>      /* mkdirat, fchmodat, fstatat, struct stat. */
#include <sys/syscall.h>   /* SYS_openat2. */
#include <sys/xattr.h>     /* flistxattr, fgetxattr, fsetxattr, XATTR_CREATE. */
#include <unistd.h>        /* close, getpid, unlinkat, geteuid, syscall. */

#define OWNED_STAMP "user.aishell.owned-v3"
#define OWNED_DIGEST_BYTES 32
enum { ROOT_XATTR_LIST = 16384, ROOT_XATTR_COUNT = 256,
       ROOT_XATTR_VALUE = 65536 };

typedef struct owned_dir {
    struct owned_dir *next;
    struct stat st;
    char path[];
} owned_dir;

/* Purpose: Pin a path without following links or crossing mounts.
 * Args: fd borrows the tree root; path is relative; flags select the type.
 * Rets: Owned O_PATH descriptor, or -1 on failure.
 */
static int owned_open(int fd, const char *path, unsigned int flags)
{
    const struct open_how how = {
        .flags = O_PATH | O_CLOEXEC | flags,
        .resolve = RESOLVE_NO_XDEV | RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH,
    };
    return (int)syscall(SYS_openat2, fd, path, &how, sizeof(how));
}

/* Purpose: Observe one path without following links or crossing mounts.
 * Args: fd borrows the tree root; path is relative; st receives metadata.
 * Rets: 0 on success, -1 when the observation is unsafe or unavailable.
 */
static int owned_stat(int fd, const char *path, struct stat *st)
{
    int entry = owned_open(fd, path, 0);
    if (entry < 0)
        return -1;
    int result = fstat(entry, st);
    return close(entry) || result ? -1 : 0;
}

/* Purpose: Add one observation to the local ownership digest.
 * Args: hash and st are borrowed; root omits ctime changed by xattr/rename.
 * Rets: 0 on success, -1 on digest failure.
 */
static int stamp_entry(EVP_MD_CTX *hash, const struct stat *st, int root)
{
    const uint64_t fields[] = {
        (uint64_t)st->st_dev, (uint64_t)st->st_ino, (uint64_t)st->st_mode,
        (uint64_t)st->st_uid, (uint64_t)st->st_gid, (uint64_t)st->st_nlink,
        (uint64_t)st->st_size, (uint64_t)st->st_mtim.tv_sec,
        (uint64_t)st->st_mtim.tv_nsec, root ? 0 : (uint64_t)st->st_ctim.tv_sec,
        root ? 0 : (uint64_t)st->st_ctim.tv_nsec,
    };
    return EVP_DigestUpdate(hash, fields, sizeof(fields)) == 1 ? 0 : -1;
}

/* Purpose: Sort xattr names regardless of the kernel list order.
 * Args: a and b point to entries in the borrowed array.
 * Rets: strcmp ordering.
 */
static int compare_xattr(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Purpose: Hash bounded root xattr names and values, except the stamp.
 * Args: fd borrows the pinned root; hash is the active SHA-256 context.
 * Rets: 0 on success, -1 on observation, size or digest failure.
 */
static int stamp_root_xattrs(int fd, EVP_MD_CTX *hash)
{
    char list[ROOT_XATTR_LIST];
    const char *names[ROOT_XATTR_COUNT];
    ssize_t length = flistxattr(fd, list, sizeof(list));
    if (length < 0 || (size_t)length > sizeof(list))
        return -1;
    size_t count = 0;
    for (const char *p = list, *end = list + length; p < end;) {
        const char *next = memchr(p, '\0', (size_t)(end - p));
        if (next == NULL || next == p)
            return -1;
        if (strcmp(p, OWNED_STAMP)) {
            if (count == ROOT_XATTR_COUNT)
                return -1;
            names[count++] = p;
        }
        p = next + 1;
    }
    const uint64_t items = count;
    if (EVP_DigestUpdate(hash, &items, sizeof(items)) != 1)
        return -1;
    if (!count)
        return 0;
    qsort(names, count, sizeof(names[0]), compare_xattr);
    char *value = malloc(ROOT_XATTR_VALUE);
    if (value == NULL)
        return -1;
    int result = 0;
    for (size_t i = 0; i < count; ++i) {
        ssize_t n = fgetxattr(fd, names[i], value, ROOT_XATTR_VALUE);
        if (n < 0 || n > ROOT_XATTR_VALUE) {
            result = -1;
            break;
        }
        const uint64_t bytes = (uint64_t)n;
        if (EVP_DigestUpdate(hash, names[i], strlen(names[i]) + 1) != 1 ||
            EVP_DigestUpdate(hash, &bytes, sizeof(bytes)) != 1 ||
            EVP_DigestUpdate(hash, value, (size_t)n) != 1) {
            result = -1;
            break;
        }
    }
    free(value);
    return result;
}

/* Purpose: Save a stamped directory once, with children before parents.
 * Args: dirs owns the list; path and st are borrowed validated observations.
 * Rets: 0 saved or already present unchanged, -1 on mismatch or allocation.
 */
static int remember_dir(owned_dir **dirs, const char *path,
                        const struct stat *st)
{
    while (*dirs && strcmp((*dirs)->path, path) > 0)
        dirs = &(*dirs)->next;
    if (*dirs && !strcmp((*dirs)->path, path))
        return pkg_same_file(st, &(*dirs)->st) ? 0 : -1;
    owned_dir *entry = malloc(sizeof(*entry) + strlen(path) + 1);
    if (entry == NULL)
        return -1;
    entry->st = *st;
    strcpy(entry->path, path);
    entry->next = *dirs;
    *dirs = entry;
    return 0;
}

/* Purpose: Bind a file and all its cleanup parents to the local stamp.
 * Args: fd/hash/path are borrowed; expected checks the file if nonnull;
 *       dirs optionally saves stamped parent identities for cleanup.
 * Rets: 0 on success, -1 for unsafe, changed or unavailable observations.
 * Notes: Paths and their count are bounded by the validated manifest.
 */
static int stamp_path(int fd, EVP_MD_CTX *hash, const char *path,
                      const struct stat *expected, owned_dir **dirs)
{
    struct stat st;
    if (owned_stat(fd, path, &st) || !S_ISREG(st.st_mode) ||
        st.st_nlink != 1 || st.st_uid != geteuid() ||
        (expected && !pkg_same_file(&st, expected)) ||
        stamp_entry(hash, &st, 0))
        return -1;
    char parent[256];
    strcpy(parent, path);
    for (char *last = strrchr(parent, '/'); last; last = strrchr(parent, '/')) {
        *last = '\0';
        if (owned_stat(fd, parent, &st) || !S_ISDIR(st.st_mode) ||
            st.st_uid != geteuid() || (st.st_mode & 0022) ||
            stamp_entry(hash, &st, 0) ||
            (dirs && remember_dir(dirs, parent, &st)))
            return -1;
    }
    return 0;
}

/* Purpose: Record or check staged file and directory ownership observations.
 * Args: fd and record are borrowed; write stamps the staged copy;
 *       dirs optionally receives cleanup observations (even on failure).
 * Rets: 0 accepted, -1 missing, changed or unavailable.
 * Notes: One fixed-size xattr; manifest order defines the observation order.
 */
static int owned_stamp(int fd, const pkg_record *record, int write,
                       owned_dir **dirs)
{
    EVP_MD_CTX *hash = EVP_MD_CTX_new();
    if (hash == NULL)
        return -1;
    int result = -1;
    struct stat st, after;
    if (EVP_DigestInit_ex(hash, EVP_sha256(), NULL) != 1 || fstat(fd, &st) ||
        !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0022) ||
        stamp_entry(hash, &st, 1) || stamp_root_xattrs(fd, hash) ||
        stamp_path(fd, hash, "pkg.json", write ? NULL : &record->file_info[0],
                   dirs))
        goto done;
    size_t i = 1;
    for (const pj_value *p = pj_get(record->manifest, "files")->child; p;
         p = p->next, ++i)
        if (stamp_path(fd, hash, p->text, write ? NULL : &record->file_info[i],
                       dirs))
            goto done;
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length;
    if (EVP_DigestFinal_ex(hash, digest, &length) != 1 ||
        length != OWNED_DIGEST_BYTES)
        goto done;
    if (write) {
        if (!fstat(fd, &after) && pkg_same_file(&st, &after))
            result = fsetxattr(fd, OWNED_STAMP, digest, length, XATTR_CREATE);
    } else {
        unsigned char stamp[OWNED_DIGEST_BYTES];
        ssize_t size = fgetxattr(fd, OWNED_STAMP, stamp, sizeof(stamp));
        if (size == OWNED_DIGEST_BYTES && !memcmp(stamp, digest, length) &&
            !fstat(fd, &after) && pkg_same_file(&st, &after))
            result = 0;
    }

done:
    EVP_MD_CTX_free(hash);
    return result;
}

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
static pkg_native_install_status publish_record(const pkg_root *root, int source,
                                             const pkg_record *record,
                                             const pkg_native_cli_hooks *cli,
                                             pkg_native_release *release,
                                             int mark_owned)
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
    if (cli != NULL && cli->preflight != NULL) {
        char staged_path[4096];
        int n = snprintf(staged_path, sizeof(staged_path), "%s/%s",
                         root->path, stage);
        if (n < 0 || (size_t)n >= sizeof(staged_path) ||
            cli->preflight(staged_path, root->path, final, record,
                           cli->context))
            goto done;
    }
    if (mark_owned && owned_stamp(fd, record, 1, NULL))
        goto done;
    if (renameat2(root->root, stage, root->root, final, RENAME_NOREPLACE))
        goto done;

    if (release != NULL) {
        strcpy(release->name, record->name);
        strcpy(release->version, record->version);
        strcpy(release->path, path);
    }
    status = cli != NULL && cli->select != NULL &&
             cli->select(record, cli->context)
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

/* Purpose: Keep CLI install hooks separate from owned-copy publication policy.
 * Args: borrowed locked inputs. Rets: publication truth.
 */
pkg_native_install_status pkg_native_publish(const pkg_root *root, int source,
                                             const pkg_record *record,
                                             const pkg_native_cli_hooks *cli,
                                             pkg_native_release *release)
{
    return publish_record(root, source, record, cli, release,
                          cli != NULL && cli->mark_owned);
}

/* Purpose: Match a named release directory to its pinned descriptor.
 * Args: root and fd are borrowed; leaf identifies the named entry.
 * Rets: 1 for the same directory, 0 if different or unavailable.
 */
static int same_directory(int root, const char *leaf, int fd)
{
    struct stat named, pinned;
    return owned_stat(root, leaf, &named) == 0 &&
           fstat(fd, &pinned) == 0 && S_ISDIR(named.st_mode) &&
           named.st_dev == pinned.st_dev && named.st_ino == pinned.st_ino;
}

/* Purpose: Compare cleanup identities and stable directory metadata.
 * Args: actual and expected are borrowed observations; directory selects type.
 * Rets: 1 for a match, 0 otherwise.
 * Notes: Our own child removals change directory times, size and link count.
 */
static int cleanup_match(const struct stat *actual, const struct stat *expected,
                         int directory)
{
    if (actual->st_uid != expected->st_uid || actual->st_gid != expected->st_gid)
        return 0;
    if (!directory)
        return S_ISREG(actual->st_mode) && pkg_same_file(actual, expected);
    return S_ISDIR(actual->st_mode) && actual->st_dev == expected->st_dev &&
           actual->st_ino == expected->st_ino &&
           actual->st_mode == expected->st_mode;
}

/* Purpose: Remove one checked name from its pinned parent.
 * Args: parent is borrowed; leaf is one component; expected is stamped state.
 * Rets: 0 removed, -1 on observation, identity, unlink or close failure.
 * Notes: Linux cannot compare and unlink a name atomically. The private store
 *        and its lock exclude untrusted writers and serialize package changes.
 */
static int owned_unlink_at(int parent, const char *leaf,
                           const struct stat *expected, int directory)
{
    int entry = owned_open(parent, leaf, directory ? O_DIRECTORY : 0);
    if (entry < 0)
        return -1;
    struct stat pinned, named;
    int failed = fstat(entry, &pinned) ||
                 !cleanup_match(&pinned, expected, directory) ||
                 fstatat(parent, leaf, &named, AT_SYMLINK_NOFOLLOW) ||
                 !cleanup_match(&named, &pinned, directory) ||
                 unlinkat(parent, leaf, directory ? AT_REMOVEDIR : 0);
    return close(entry) || failed ? -1 : 0;
}

/* Purpose: Resolve and match the cleanup parent, then remove one entry.
 * Args: root and dirs are borrowed; path is validated; expected describes leaf.
 * Rets: 0 removed, -1 on any failure, including missing entries.
 */
static int owned_unlink(int root, const owned_dir *dirs, const char *path,
                        const struct stat *expected, int directory)
{
    char parent_path[256];
    strcpy(parent_path, path);
    char *slash = strrchr(parent_path, '/');
    if (!slash)
        return owned_unlink_at(root, path, expected, directory);
    *slash = '\0';
    for (; dirs && strcmp(dirs->path, parent_path); dirs = dirs->next) {}
    if (!dirs)
        return -1;
    int parent = owned_open(root, parent_path, O_DIRECTORY);
    if (parent < 0)
        return -1;
    struct stat pinned;
    int failed = fstat(parent, &pinned) ||
                 !cleanup_match(&pinned, &dirs->st, 1) ||
                 owned_unlink_at(parent, slash + 1, expected, directory);
    return close(parent) || failed ? -1 : 0;
}

/* Purpose: Clean only proven entries of a detached native release.
 * Args: fd is the pinned release; record and dirs hold verified observations.
 * Rets: 0 cleaned, -1 at the first failure, without retrying or republishing.
 */
static int owned_cleanup(int fd, const pkg_record *record, const owned_dir *dirs)
{
    size_t i = 1;
    for (const pj_value *p = pj_get(record->manifest, "files")->child; p;
         p = p->next, ++i)
        if (owned_unlink(fd, dirs, p->text, &record->file_info[i], 0))
            return -1;
    for (const owned_dir *d = dirs; d; d = d->next)
        if (owned_unlink(fd, dirs, d->path, &d->st, 1))
            return -1;
    return owned_unlink_at(fd, "pkg.json", &record->file_info[0], 0);
}

/* Purpose: Remove only a proven owned, inactive native release.
 * Args: name/version identify the release; protect checks catalog sharing;
 *       errors borrows a diagnostic stream.
 * Rets: 0 complete removal; -1 rejected or incomplete cleanup.
 * Notes: The store lock covers validation, detach and owned-file cleanup.
 */
pkg_remove_result pkg_native_uninstall(const char *name, const char *version,
                                       int (*protect)(int), FILE *errors,
                                       pkg_remove_policy policy,
                                       const pkg_native_remove_hooks *hooks)
{
    pkg_remove_result result = {.status = PKG_REMOVE_INVALID_REQUEST};
    if (!pkg_name_valid(name) || !pkg_native_version_valid(version) ||
        protect == NULL ||
        (policy != PKG_REMOVE_INACTIVE && policy != PKG_REMOVE_DEACTIVATE) ||
        (hooks && (!hooks->prepare || !hooks->finish)))
        return result;
    pkg_root root;
    int opened = pkg_root_open_existing(&root);
    if (opened) {
        result.status = opened > 0 ? PKG_REMOVE_NOT_FOUND : PKG_REMOVE_IO_ERROR;
        if (errors)
            fputs("pkg: release or locked store unavailable\n", errors);
        return result;
    }
    result.status = PKG_REMOVE_REJECTED;
    const char *diagnostic = "release missing, changed or not owned";
    char leaf[90], retired[80];
    snprintf(leaf, sizeof(leaf), "%s-%s", name, version);
    int fd = -1, detached = 0, active = -1, clear_selection = 0;
    void *ticket = NULL;
    pkg_record record = {0};
    owned_dir *dirs = NULL;
    pkg_fs_status release_state;
    fd = pkg_child_dir_checked(root.root, leaf, 0, 1, &release_state);
    if (fd < 0) {
        result.status = release_state == PKG_FS_ABSENT ? PKG_REMOVE_NOT_FOUND :
                        release_state == PKG_FS_INVALID ? PKG_REMOVE_REJECTED :
                                                         PKG_REMOVE_IO_ERROR;
        goto done;
    }
    if (protect(fd)) {
        diagnostic = "release belongs to the current catalog or its identity "
                     "is unclear";
        goto done;
    }
    if (!same_directory(root.root, leaf, fd) ||
        pkg_native_record(fd, &record, 1, NULL) != PKG_RECORD_OK ||
        strcmp(record.name, name) || strcmp(record.version, version) ||
        owned_stamp(fd, &record, 0, NULL) ||
        !same_directory(root.root, leaf, fd))
        goto done;

    {
        pkg_fs_status state;
        active = pkg_child_dir_checked(root.root, ".active", 0, 1, &state);
        if (active < 0 && state != PKG_FS_ABSENT) {
            result.status = state == PKG_FS_INVALID ? PKG_REMOVE_REJECTED :
                                                      PKG_REMOVE_IO_ERROR;
            diagnostic = "selection is unsafe or unavailable";
            goto done;
        }
        if (active >= 0) {
            char *selected = NULL;
            pkg_selection_read_status selection =
                pkg_selection_read(active, name, &selected);
            clear_selection = selection == PKG_SELECTION_PRESENT &&
                              !strcmp(selected, version);
            free(selected);
            if (selection != PKG_SELECTION_PRESENT &&
                selection != PKG_SELECTION_ABSENT) {
                result.status = selection == PKG_SELECTION_INVALID ?
                                PKG_REMOVE_REJECTED : PKG_REMOVE_IO_ERROR;
                diagnostic = "selection is unsafe or unavailable";
                goto done;
            }
        }
        if (clear_selection && policy == PKG_REMOVE_INACTIVE) {
            result.status = PKG_REMOVE_ACTIVE;
            diagnostic = "release is active or the selection is unsafe";
            goto done;
        }
    }
    if (hooks != NULL) {
        char path[4096];
        int n = snprintf(path, sizeof(path), "%s/%s", root.path, leaf);
        if (n < 0 || (size_t)n >= sizeof(path) ||
            hooks->prepare(&root, fd, path, name, version, &ticket)) {
            diagnostic = "cannot prepare release retirement";
            goto done;
        }
    }
    /* After detach, a cleanup failure cannot expose a partial installation. */
    snprintf(retired, sizeof(retired), ".removed-%ld", (long)getpid());
    diagnostic = "cannot detach release; nothing removed";
    if (renameat2(root.root, leaf, root.root, retired, RENAME_NOREPLACE)) {
        result.status = PKG_REMOVE_IO_ERROR;
        goto done;
    }
    detached = 1;
    if (ticket != NULL) {
        hooks->finish(ticket, 1);
        ticket = NULL;
    }
    if (clear_selection && unlinkat(active, name, 0)) {
        diagnostic = "release detached; selection cleanup failed";
        goto done;
    }
    struct stat pinned, named;
    if (fstat(fd, &pinned) == 0 && same_directory(root.root, retired, fd) &&
        owned_stamp(fd, &record, 0, &dirs) == 0 &&
        owned_cleanup(fd, &record, dirs) == 0 &&
        same_directory(root.root, retired, fd) &&
        fstatat(root.root, retired, &named, AT_SYMLINK_NOFOLLOW) == 0 &&
        cleanup_match(&named, &pinned, 1) &&
        unlinkat(root.root, retired, AT_REMOVEDIR) == 0) {
        detached = 2;
        diagnostic = NULL;
    }

done:
    if (ticket != NULL)
        hooks->finish(ticket, 0);
    while (dirs) {
        owned_dir *next = dirs->next;
        free(dirs);
        dirs = next;
    }
    record_free(&record);
    int failed = fd >= 0 && close(fd);
    if (active >= 0 && close(active))
        failed = 1;
    if (pkg_root_close(&root) || failed) {
        if (!detached)
            result.status = PKG_REMOVE_IO_ERROR;
        if (diagnostic == NULL)
            diagnostic = "release removed; close failed";
    }
    result.diagnostic = diagnostic;
    result.committed = detached != 0;
    result.cleanup_pending = detached == 1;
    if (result.cleanup_pending)
        snprintf(result.residue, sizeof(result.residue), "%s", retired);
    if (detached)
        result.status = diagnostic == NULL ? PKG_REMOVE_OK :
                                             PKG_REMOVE_COMMITTED_WITH_ERROR;
    if (errors && diagnostic != NULL) {
        if (detached == 1)
            fprintf(errors, "pkg: release detached; cleanup failed in %s\n",
                    retired);
        else
            fprintf(errors, "pkg: %s\n", diagnostic);
    }
    return result;
}

/* Purpose: Adapt the typed transaction to existing CLI callers.
 * Args: inputs are borrowed. Rets: 0 complete, -1 refused or committed error.
 */
int pkg_native_remove_live(const char *name, const char *version,
                           int (*protect)(int), FILE *errors,
                           const pkg_native_remove_hooks *hooks)
{
    pkg_remove_result result = pkg_native_uninstall(name, version, protect,
        errors, hooks ? PKG_REMOVE_DEACTIVATE : PKG_REMOVE_INACTIVE, hooks);
    return result.status == PKG_REMOVE_OK ? 0 : -1;
}

/* Purpose: Preserve the legacy inactive-only removal API.
 * Args: exact identity, catalog guard and errors are borrowed. Rets: status.
 */
int pkg_native_remove(const char *name, const char *version,
                      int (*protect)(int), FILE *errors)
{
    return pkg_native_remove_live(name, version, protect, errors, NULL);
}

/* Purpose: Match an existing immutable copy to the requested source bytes.
 * Args: source, installed and validated records are borrowed. Rets: boolean.
 */
static int same_payload(int source, int installed, const pkg_record *record,
                         const pkg_record *existing)
{
    if (record->raw_length != existing->raw_length ||
        memcmp(record->raw_manifest, existing->raw_manifest, record->raw_length))
        return 0;
    size_t index = 1;
    for (const pj_value *p = pj_get(record->manifest, "files")->child; p;
         p = p->next, ++index) {
        size_t first_length = 0, second_length = 0;
        struct stat first, second;
        char *a = pkg_read_file(source, p->text, 16777216, &first_length, &first);
        char *b = pkg_read_file(installed, p->text, 16777216,
                                 &second_length, &second);
        int same = a != NULL && b != NULL && first_length == second_length &&
                   pkg_same_file(&first, &record->file_info[index]) &&
                   pkg_same_file(&second, &existing->file_info[index]) &&
                   memcmp(a, b, first_length) == 0;
        free(a);
        free(b);
        if (!same)
            return 0;
    }
    return 1;
}

/* Purpose: Materialize an owned catalog copy without loading native code.
 * Args: source and its validated record are borrowed. Rets: 0 ready, -1 failed.
 */
int pkg_native_acquire(int source, const pkg_record *record)
{
    if (pkg_install_disjoint(source))
        return -1;
    pkg_root root;
    if (pkg_root_open(&root, 1))
        return -1;
    char leaf[90];
    snprintf(leaf, sizeof(leaf), "%s-%s", record->name, record->version);
    pkg_fs_status state;
    int fd = pkg_child_dir_checked(root.root, leaf, 0, 1, &state);
    int result = -1;
    if (fd >= 0) {
        pkg_record existing = {0};
        if (pkg_native_record(fd, &existing, 1, NULL) == PKG_RECORD_OK &&
            !strcmp(existing.name, record->name) &&
            !strcmp(existing.version, record->version) &&
            owned_stamp(fd, &existing, 0, NULL) == 0 &&
            same_payload(source, fd, record, &existing))
            result = 0;
        record_free(&existing);
        if (close(fd))
            result = -1;
    } else if (state == PKG_FS_ABSENT) {
        result = publish_record(&root, source, record, NULL, NULL, 1) ==
                 PKG_NATIVE_INSTALLED ? 0 : -1;
    }
    return pkg_root_close(&root) || result ? -1 : 0;
}

/* Purpose: Install a validated record without selecting or loading.
 * Args: fd and record are borrowed; release receives publication details.
 * Rets: Rejected, installed, or published with a later error.
 */
static pkg_native_install_status install_record(int fd,
                                              const pkg_record *record,
                                              pkg_native_release *release,
                                              int mark_owned)
{
    pkg_root root;
    pkg_native_install_status status = PKG_NATIVE_REJECTED;
    if (pkg_root_open(&root, 1) == 0)
        status = publish_record(&root, fd, record, NULL, release, mark_owned);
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
        status = install_record(source, &record, release, 0);
    record_free(&record);
    return status;
}

/* Purpose: Publish a stamped installed copy from a pinned trusted source.
 * Args: source is borrowed; release is output; errors is optional.
 * Rets: Publication truth; no module inspection, activation or selection.
 */
pkg_native_install_status pkg_native_install_owned_guarded_fd(int source,
                                                pkg_native_release *release,
                                                FILE *errors,
                                                int (*retired)(const char *,
                                                               const char *),
                                                int *restart_required)
{
    *release = (pkg_native_release){0};
    if (restart_required)
        *restart_required = 0;
    pkg_record record = {0};
    pkg_native_install_status status = PKG_NATIVE_REJECTED;
    if (!pkg_install_disjoint(source) &&
        pkg_native_record(source, &record, 0, errors) == PKG_RECORD_OK) {
        if (retired && retired(record.name, record.version)) {
            if (restart_required)
                *restart_required = 1;
        } else {
            status = install_record(source, &record, release, 1);
        }
    }
    record_free(&record);
    return status;
}

/* Purpose: Keep owned publication usable outside a command-host process.
 * Args: borrowed pinned source and outputs. Rets: publication truth.
 */
pkg_native_install_status pkg_native_install_owned_fd(int source,
                                                pkg_native_release *release,
                                                FILE *errors)
{
    return pkg_native_install_owned_guarded_fd(source, release, errors,
                                               NULL, NULL);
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
    pkg_native_install_status status = install_record(fd, &record, release, 0);
    record_free(&record);
    if (close(fd) && status == PKG_NATIVE_INSTALLED)
        return PKG_NATIVE_PUBLISHED_WITH_ERROR;
    return status;
}
