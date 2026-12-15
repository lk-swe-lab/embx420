/* Summary: Call exact installed-package activation in an empty host.
 * Purpose: Check the typed operation without loading the pkg command.
 */

#define _POSIX_C_SOURCE 200809L
#include "host_catalog.h"   /* host_catalog_init, host_catalog_load. */
#include "module_runtime.h" /* module_runtime_set_explicit, host identity. */
#include "registry.h"       /* find_command. */
#include <stdio.h>          /* fprintf, fputs, stderr. */
#include <string.h>         /* strcmp. */
#include <errno.h>          /* errno, EIO. */
#include <stdlib.h>         /* getenv. */
#include <sys/stat.h>       /* fstatat and struct stat. */
#include <unistd.h>         /* unlinkat. */

#include "host_pkg_selection.h" /* Exact activation request and result. */

static int fail_publication;
static int fail_cleanup;
static int selection_renamed;
static int observe_opens;
static int module_opens;
static int check_temp_namespace;
static int fail_remove_payload;
static int guard_detach;
static int observe_cleanup_identity;
static int cleanup_detached;
static int cleanup_observed;
static int catalog_probe;
static int catalog_observed;

int __real_fstatat(int, const char *, struct stat *, int);
int __real_renameat2(int, const char *, int, const char *, unsigned int);

/* Purpose: Supply only synthetic catalog identities or an observation error.
 * Args: Same as fstatat. Rets: Real result or test result.
 */
int __wrap_fstatat(int fd, const char *leaf, struct stat *st, int flags)
{
    if (catalog_probe && !strcmp(leaf, "sample-1.0.0")) {
        if (flags == 0)
            return __real_fstatat(fd, leaf, st, flags);
        catalog_observed = 1;
        if (catalog_probe == 1) {
            const char *path = getenv("AISHELL_TEST_RELEASE");
            return path ? stat(path, st) : -1;
        }
        errno = EIO;
        return -1;
    }
    int result = __real_fstatat(fd, leaf, st, flags);
    if (observe_cleanup_identity && cleanup_detached && !result &&
        S_ISREG(st->st_mode)) {
        cleanup_observed = 1;
        st->st_ino ^= 1;
    }
    return result;
}

/* Purpose: Never detach a release in a refusal-only regression fixture.
 * Args: Same as renameat2. Rets: Real result or injected EIO.
 */
int __wrap_renameat2(int from, const char *source, int to,
                     const char *target, unsigned int flags)
{
    if (guard_detach) {
        fputs("unexpected detach attempt\n", stderr);
        errno = EIO;
        return -1;
    }
    int result = __real_renameat2(from, source, to, target, flags);
    if (observe_cleanup_identity && !result &&
        !strncmp(target, ".removed-", 9))
        cleanup_detached = 1;
    return result;
}

void *__real_dlopen(const char *, int);

/* Purpose: Count module opens at a known restart boundary.
 * Args: path and flags are the real dlopen inputs.
 * Rets: Real loader result.
 */
void *__wrap_dlopen(const char *path, int flags)
{
    module_opens += observe_opens;
    const char *final = getenv("AISHELL_TEST_REJECT_OPEN");
    if (final && strstr(path, final))
        fputs("install reopened the final module path\n", stderr);
    return __real_dlopen(path, flags);
}

int __real_renameat(int, const char *, int, const char *);
int __real_close(int);
int __real_unlinkat(int, const char *, int);

/* Purpose: Fail cleanup on an owned file after removal detaches the release.
 * Args: Same as unlinkat. Rets: Real result or injected EIO.
 */
int __wrap_unlinkat(int fd, const char *leaf, int flags)
{
    if (observe_cleanup_identity) {
        fputs("unexpected cleanup write attempt\n", stderr);
        errno = EIO;
        return -1;
    }
    if (fail_remove_payload && flags == 0 && !strcmp(leaf, "hello.md")) {
        fail_remove_payload = 0;
        errno = EIO;
        return -1;
    }
    return __real_unlinkat(fd, leaf, flags);
}

/* Purpose: Fail only the selection commit in the publication fault case.
 * Args: Same as renameat. Rets: Rename result or injected EIO.
 */
int __wrap_renameat(int from, const char *source, int to, const char *target)
{
    if (check_temp_namespace && !strcmp(target, "hello") &&
        source[0] != '.') {
        fputs("selection staging name not in private namespace\n", stderr);
        errno = EIO;
        return -1;
    }
    if (fail_publication && !strcmp(target, "hello")) {
        errno = EIO;
        return -1;
    }
    int result = __real_renameat(from, source, to, target);
    if (result == 0 && !strcmp(target, "hello"))
        selection_renamed = 1;
    return result;
}

/* Purpose: Report a close failure after committing, without leaking the fd.
 * Args: fd is owned. Rets: Real close result or injected EIO.
 */
int __wrap_close(int fd)
{
    int result = __real_close(fd);
    if (fail_cleanup && selection_renamed) {
        fail_cleanup = 0;
        errno = EIO;
        return -1;
    }
    return result;
}

/* Purpose: Check an operation result and label any mismatch.
 * Args: actual/expected are statuses; label is borrowed.
 * Rets: 0 if equal, 1 otherwise.
 */
static int expect(pkg_selection_status actual, pkg_selection_status expected,
                  const char *label)
{
    if (actual == expected)
        return 0;
    fprintf(stderr, "%s: expected %d, got %d\n", label, expected, actual);
    return 1;
}

/* Purpose: Simulate another session recording a pending replacement.
 * Args: none. Rets: 0 on success; nonzero on fixture failure.
 */
static int set_pending(void)
{
    char path[4096];
    int size = snprintf(path, sizeof(path), "%s/.mysh/pkgs/.active/hello",
                        getenv("HOME"));
    if (size < 0 || (size_t)size >= sizeof(path))
        return 1;
    FILE *out = fopen(path, "w");
    if (out == NULL)
        return 1;
    int failed = fputs("0.3.0", out) < 0;
    return fclose(out) != 0 || failed;
}

/* Purpose: Exercise one state transition per fixture process.
 * Args: mode selects a test case. Rets: 0 on success, 1 on a mismatch.
 */
static int exercise(const char *mode)
{
    pkg_selection_request old = {"hello", "0.2.0"};
    pkg_selection_request newer = {"hello", "0.3.0"};
    if (!strcmp(mode, "remove-current-catalog") ||
        !strcmp(mode, "remove-dir-metadata") ||
        !strcmp(mode, "remove-root-metadata") ||
        !strcmp(mode, "remove-catalog-identity") ||
        !strcmp(mode, "remove-catalog-stat-fault")) {
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("pkg"))
            return 1;
        const cmd_spec_t *pkg = find_command("pkg");
        char *args[] = {"pkg", "remove", "hello", "0.2.0", NULL};
        guard_detach = 1;
        catalog_probe = !strcmp(mode, "remove-catalog-identity") ? 1 :
                        !strcmp(mode, "remove-catalog-stat-fault") ? 2 : 0;
        if (!pkg || pkg->run(4, args) != 1)
            return 1;
        if (catalog_probe && !catalog_observed)
            fputs("catalog directory identity not checked\n", stderr);
        return 0;
    }
    if (!strcmp(mode, "remove-cleanup") ||
        !strcmp(mode, "remove-cleanup-identity")) {
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("pkg"))
            return 1;
        const cmd_spec_t *pkg = find_command("pkg");
        char *args[] = {"pkg", "remove", "hello", "0.2.0", NULL};
        observe_cleanup_identity = !strcmp(mode, "remove-cleanup-identity");
        fail_remove_payload = !observe_cleanup_identity;
        return !pkg || pkg->run(4, args) != 1 || fail_remove_payload ||
               (observe_cleanup_identity && !cleanup_observed);
    }
    if (!strcmp(mode, "install-prepared")) {
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("pkg"))
            return 1;
        const cmd_spec_t *pkg = find_command("pkg");
        char *args[] = {"pkg", "install", getenv("AISHELL_TEST_SOURCE"), NULL};
        if (!pkg || pkg->run(3, args))
            return 1;
        const cmd_spec_t *live = find_command("hello");
        if (!live) {
            fputs("install committed without publishing hello\n", stderr);
            return 1;
        }
        return expect(host_pkg_deactivate_exact(old), PKG_SELECTION_OK,
                      "deactivate installed route") || find_command("hello");
    }
    if (!strcmp(mode, "mixed-pending")) {
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("pkg") ||
            expect(host_pkg_activate_exact(old), PKG_SELECTION_OK,
                   "typed activate before CLI replacement"))
            return 1;
        const cmd_spec_t *pkg = find_command("pkg");
        const cmd_spec_t *live = find_command("hello");
        char *use[] = {"pkg", "use", "hello", "0.3.0", NULL};
        char *remove[] = {"pkg", "remove", "hello", NULL};
        return !pkg || !live || pkg->run(4, use) ||
               find_command("hello") != live ||
               expect(host_pkg_deactivate_exact(old),
                      PKG_SELECTION_VERSION_MISMATCH, "CLI pending") ||
               pkg->run(3, remove) || find_command("hello") != NULL;
    }
    if (!strcmp(mode, "mixed")) {
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("pkg"))
            return 1;
        const cmd_spec_t *pkg = find_command("pkg");
        char *args[] = {"pkg", "use", "hello", "0.2.0", NULL};
        if (!pkg || pkg->run(4, args) || !find_command("hello") ||
            expect(host_pkg_deactivate_exact(old), PKG_SELECTION_OK,
                   "typed deactivate after CLI use") || find_command("hello") ||
            pkg->run(4, args))
            return 1;
        const cmd_spec_t *live = find_command("hello");
        if (!live) {
            fputs("CLI reselect did not restore hello\n", stderr);
            return 1;
        }
        return live->run(1, args + 2);
    }
    if (!strcmp(mode, "invalid"))
        return expect(host_pkg_activate_exact((pkg_selection_request){
                          "hello", NULL}), PKG_SELECTION_INVALID_REQUEST,
                      "missing version") ||
               expect(host_pkg_deactivate_exact((pkg_selection_request){
                          "../hello", "0.2.0"}), PKG_SELECTION_INVALID_REQUEST,
                      "path operand") || find_command("hello") != NULL;
    if (!strcmp(mode, "missing"))
        return expect(host_pkg_activate_exact((pkg_selection_request){
                          "hello", "0.4.0"}), PKG_SELECTION_NOT_FOUND,
                      "missing retained release") ||
               find_command("hello") != NULL;
    if (!strcmp(mode, "conflict"))
        return module_runtime_external_add("omega=/bin/false") ||
               expect(host_pkg_activate_exact((pkg_selection_request){
                          "sample", "1.0.0"}), PKG_SELECTION_REJECTED,
                      "conflict on second command") ||
               find_command("alpha") != NULL || find_command("omega") != NULL;
    if (!strcmp(mode, "installed-origin")) {
        pkg_selection_request sample = {"sample", "1.0.0"};
        if (expect(host_pkg_activate_exact(sample), PKG_SELECTION_OK,
                   "installed sample") ||
            host_catalog_init(getenv("AISHELL_CATALOG")))
            return 1;
        const cmd_spec_t *live = find_command("alpha");
        if (host_catalog_load("sample") == 0) {
            fputs("catalog accepted a route from the installed store\n",
                  stderr);
            return 1;
        }
        return live == NULL || find_command("alpha") != live;
    }
    if (!strcmp(mode, "catalog-remove")) {
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("pkg") || host_catalog_load("sample"))
            return 1;
        const cmd_spec_t *pkg = find_command("pkg");
        const cmd_spec_t *live = find_command("alpha");
        char *args[] = {"pkg", "remove", "sample", NULL};
        if (!pkg || !live || pkg->run(3, args))
            return 1;
        if (find_command("alpha") != NULL ||
            !module_runtime_package_mapped("sample", "1.0.0")) {
            fputs("CLI remove did not hide and retain the catalog route\n",
                  stderr);
            return 1;
        }
        if (host_catalog_load("sample") || find_command("alpha") != live) {
            fputs("catalog deactivation was not reversible\n", stderr);
            return 1;
        }
        return 0;
    }
    if (!strcmp(mode, "catalog-origin")) {
        pkg_selection_request sample = {"sample", "1.0.0"};
        if (host_catalog_init(getenv("AISHELL_CATALOG")) ||
            host_catalog_load("sample"))
            return 1;
        const cmd_spec_t *original = find_command("alpha");
        return original == NULL ||
               expect(host_pkg_activate_exact(sample),
                      PKG_SELECTION_RESTART_REQUIRED, "catalog provenance") ||
               expect(host_pkg_deactivate_exact(sample),
                      PKG_SELECTION_VERSION_MISMATCH, "catalog route") ||
               find_command("alpha") != original;
    }
    if (!strcmp(mode, "publication")) {
        fail_publication = 1;
        return expect(host_pkg_activate_exact(old), PKG_SELECTION_IO_ERROR,
                      "failed publication") || find_command("hello") != NULL;
    }
    if (!strcmp(mode, "cleanup")) {
        fail_cleanup = 1;
        return expect(host_pkg_activate_exact(old),
                      PKG_SELECTION_COMMITTED_WITH_ERROR, "failed cleanup") ||
               find_command("hello") == NULL;
    }
    if (!strcmp(mode, "temp-namespace"))
        check_temp_namespace = 1;
    if (expect(host_pkg_activate_exact(old), PKG_SELECTION_OK, "activate"))
        return 1;
    const cmd_spec_t *live = find_command("hello");
    if (live == NULL)
        return 1;
    if (check_temp_namespace)
        return 0;
    if (!strcmp(mode, "repeat")) {
        for (int i = 0; i < 2050; ++i)
            if (expect(host_pkg_activate_exact(old), PKG_SELECTION_OK,
                       "repeated selection") || find_command("hello") != live)
                return 1;
        return 0;
    }
    if (!strcmp(mode, "restart-no-open")) {
        observe_opens = 1;
        if (expect(host_pkg_activate_exact(newer),
                   PKG_SELECTION_RESTART_REQUIRED, "known restart"))
            return 1;
        if (module_opens) {
            fputs("restart inspected a different release\n", stderr);
            return 1;
        }
        return find_command("hello") != live;
    }
    if (!strcmp(mode, "wrong-version"))
        return expect(host_pkg_deactivate_exact(newer),
                      PKG_SELECTION_VERSION_MISMATCH, "wrong version") ||
               find_command("hello") != live;
    if (!strcmp(mode, "pending"))
        return set_pending() ||
               expect(host_pkg_deactivate_exact(old),
                      PKG_SELECTION_VERSION_MISMATCH, "newer pending") ||
               expect(host_pkg_deactivate_exact(newer),
                      PKG_SELECTION_VERSION_MISMATCH, "older visible") ||
               find_command("hello") != live;
    if (!strcmp(mode, "restart-visible"))
        return expect(host_pkg_activate_exact(newer),
                      PKG_SELECTION_RESTART_REQUIRED, "replacement visible") ||
               find_command("hello") != live;
    if (expect(host_pkg_deactivate_exact(old), PKG_SELECTION_OK,
               "deactivate") || find_command("hello") != NULL)
        return 1;
    if (!strcmp(mode, "deactivate")) {
        char name[] = "hello";
        char *argv[] = {name, NULL};
        return live->run(1, argv); /* Borrowed callback is still mapped. */
    }
    if (!strcmp(mode, "reactivate"))
        return expect(host_pkg_activate_exact(old), PKG_SELECTION_OK,
                      "reactivate same release") ||
               find_command("hello") != live;
    if (!strcmp(mode, "restart-hidden"))
        return expect(host_pkg_activate_exact(newer),
                      PKG_SELECTION_RESTART_REQUIRED, "replacement hidden") ||
               find_command("hello") != NULL;
    return 1;
}

/* Purpose: Activate the requested release and call its registered command.
 * Args: optional mode selects a failure or deactivation test.
 * Rets: Command status, or 1 for a failed check.
 */
int main(int argc, char **argv)
{
    module_runtime_set_explicit(1);
    host_pkg_selection_enable();
    if (find_command("hello") || find_command("pkg")) {
        fputs("expected empty registry before activation\n", stderr);
        return 1;
    }
    if (argc == 2)
        return exercise(argv[1]);
    pkg_selection_request request = {.name = "hello", .version = "0.2.0"};
    pkg_selection_status status = host_pkg_activate_exact(request);
    if (status != PKG_SELECTION_OK) {
        fprintf(stderr, "exact activation: expected OK, got %d\n", (int)status);
        return 1;
    }
    const cmd_spec_t *command = find_command("hello");
    if (!command || find_command("pkg")) {
        fputs("expected hello to be visible without pkg\n", stderr);
        return 1;
    }
    const aishell_host_v1 *host = module_runtime_api();
    const char *name = NULL, *version = NULL;
    host->identity(host->context, command->name, &name, &version);
    if (!name || !version || strcmp(name, "hello") ||
        strcmp(version, "0.2.0")) {
        fputs("wrong registered package identity after exact activation\n",
              stderr);
        return 1;
    }
    char command_name[] = "hello";
    char *args[] = {command_name, NULL};
    return command->run(1, args);
}
