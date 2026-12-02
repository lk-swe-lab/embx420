#include "pkg_native.h" /* Exact native release lookup. */
#include "registry.h"   /* find_command. */
#include <stdio.h>     /* printf, puts. */
#include <string.h>    /* strcmp. */
#include <sys/resource.h> /* getrlimit, setrlimit, RLIMIT_NOFILE. */
#include <unistd.h>    /* close, dup. */

/* Purpose: Satisfy the unused executable package backend's host hook.
 * Args: name is unused.
 * Rets: NULL.
 */
const cmd_spec_t *find_command(const char *name)
{
    (void)name;
    return NULL;
}

/* Purpose: Leave one descriptor slot for opening the release directory.
 * Args: fd borrows an open descriptor; saved receives the previous limit.
 * Rets: 0 on success, -1 on failure.
 */
static int limit_descriptors(int fd, struct rlimit *saved)
{
    if (getrlimit(RLIMIT_NOFILE, saved) != 0)
        return -1;
    int slot = dup(fd);
    if (slot < 0 || close(slot) != 0)
        return -1;
    struct rlimit limited = *saved;
    limited.rlim_cur = (rlim_t)slot + 1;
    return setrlimit(RLIMIT_NOFILE, &limited);
}

/* Purpose: Read one exact identity and report only the returned result.
 * Args: name and version borrow tokens; fail_read limits descriptor slots.
 * Rets: 0 for a reported outcome, 1 on an invalid result or store failure.
 */
static int lookup(const char *name, const char *version, int fail_read)
{
    static const char *const labels[] = {
        "found", "absent", "invalid", "failed"
    };
    pkg_root root;
    if (pkg_root_open_existing(&root))
        return 1;
    struct rlimit saved;
    if (fail_read && limit_descriptors(root.root, &saved) != 0) {
        pkg_root_close(&root);
        return 1;
    }
    pkg_record record = {0};
    char path[4096] = "not cleared";
    pkg_release_status status = pkg_native_lookup(&root, name, version,
                                                 &record, path, NULL);
    int restore = fail_read ? setrlimit(RLIMIT_NOFILE, &saved) : 0;
    int result = pkg_root_close(&root);
    if (status == PKG_RELEASE_FOUND)
        printf("found %s %s %s\n", record.name, record.version, path);
    else if (record.manifest || record.metadata || record.description ||
             record.name || record.raw_length ||
             record.version || record.file_info || record.raw_manifest ||
             record.directory || path[0])
        result = -1;
    else
        puts(labels[status]);
    record_free(&record);
    return result != 0 || restore != 0;
}

/* Purpose: Report the install-only result and exact release identity.
 * Args: source borrows a local package directory path.
 * Rets: 0 for a valid result, 1 for unexpected identity output.
 */
static int install(const char *source)
{
    pkg_native_release release = {"not cleared", "not cleared", "not cleared"};
    pkg_native_install_status status = pkg_native_install(source, &release,
                                                          NULL);
    switch (status) {
    case PKG_NATIVE_REJECTED:
        if (release.name[0] || release.version[0] || release.path[0])
            return 1;
        puts("rejected");
        return 0;
    case PKG_NATIVE_INSTALLED:
    case PKG_NATIVE_PUBLISHED_WITH_ERROR:
        printf("%s %s %s %s\n",
               status == PKG_NATIVE_INSTALLED ? "installed" : "published",
               release.name, release.version, release.path);
        return 0;
    }
    return 1;
}

/* Purpose: Drive the shared native package API in a private store.
 * Args: argc and argv are process arguments.
 * Rets: Driver exit status.
 */
int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "lookup"))
        return lookup(argv[2], argv[3], 0);
    if (argc == 4 && !strcmp(argv[1], "lookup-fail-read"))
        return lookup(argv[2], argv[3], 1);
    if (argc == 3 && !strcmp(argv[1], "install"))
        return install(argv[2]);
    return 2;
}
