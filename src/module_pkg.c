#define _GNU_SOURCE
#include "cmd_pkg.h"      /* cmd_pkg_spec. */
#include "cmd_metadata.h" /* cmd_metadata_write. */
#include "module_usage.h" /* Schema-3 usage-only exporter. */
#include "module_abi.h"   /* Public host callbacks only. */
#include "pkg_inventory.h" /* Native inventory and pkg list API. */
#include "pkg_native.h"   /* Native lookup and publication. */
#include "pkg_record.h"   /* record_free. */
#include "pkg_schema.h"   /* pkg_text. */
#include "pkg_fs.h"       /* No-follow filesystem and root locking. */
#include <dirent.h>       /* fdopendir, readdir, closedir. */
#include <errno.h>        /* errno, ENOENT, EEXIST. */
#include <fcntl.h>        /* openat, O_*. */
#include <stdlib.h>       /* free, getenv. */
#include <string.h>       /* strcmp, strlen, strncmp, memcpy. */
#include <sys/stat.h>     /* fchmod. */
#include <unistd.h>       /* close, write, fsync, getpid, unlinkat. */

static const aishell_host_v1 *host;
static unsigned long sequence;
typedef struct {
    char name[64];
    char version[24];
    int seen;
    int warned;
    int allowed;
} observed_package;
static observed_package observed[64];
static size_t observed_count;

/* Purpose: Bind the public host API for this package-manager instance.
 * Args: api borrows process-lifetime immutable callbacks.
 * Rets: void.
 */
void pkg_bind(const aishell_host_v1 *api) { host = api; }

/* Purpose: Read optional policy tail safely. Args: none. Rets: flag. */
static int explicit_only(void)
{
    return host->size >= offsetof(aishell_host_v1, explicit_only) +
                             sizeof(host->explicit_only) &&
           host->explicit_only != NULL && host->explicit_only(host->context);
}

/* Purpose: Adapt retained legacy validation's collision oracle to the API.
 * Args: name borrows a command name.
 * Rets: Borrowed command, or NULL.
 * Notes: This hidden adapter is not a host/global ELF dependency.
 */
const cmd_spec_t *find_command(const char *name)
{
    return host->find(host->context, name);
}

/* Purpose: Diagnose a recoverable package failure without disabling the host.
 * Args: message borrows fixed diagnostic text.
 * Rets: -1.
 */
static int failure(const char *message)
{
    fprintf(stderr, "pkg: %s\n", message);
    return -1;
}

/* Purpose: Atomically change one active selection without unsafe replacement.
 * Args: active borrows a locked private directory; name/version are valid;
 *       NULL version removes selection without deleting immutable libraries.
 * Rets: 0 committed, -1 no successful selection change.
 */
static int selection_write(int active, const char *name, const char *version)
{
    char *old = NULL;
    int state = pkg_selection_read(active, name, &old);
    free(old);
    if (state < 0)
        return -1;
    if (version == NULL)
        return state == 1 ? -1 : unlinkat(active, name, 0);
    char temporary[80];
    snprintf(temporary, sizeof(temporary), "tmp-%ld-%lu", (long)getpid(),
             sequence++);
    int fd = openat(active, temporary,
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    int status = 0;
    size_t used = 0, length = strlen(version);
    while (used < length) {
        ssize_t wrote = write(fd, version + used, length - used);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0) {
            status = -1;
            break;
        }
        used += (size_t)wrote;
    }
    if (fchmod(fd, 0600) || fsync(fd))
        status = -1;
    if (close(fd))
        status = -1;
    if (!status)
        status = renameat(active, temporary, active, name);
    if (status != 0)
        unlinkat(active, temporary, 0);
    return status;
}

/* Purpose: Compare schema-valid JSON, normalizing member order and zero.
 * Args: a and b borrow bounded parsed trees.
 * Rets: Nonzero for equal values and ordered array elements.
 */
static int json_equal(const pj_value *a, const pj_value *b)
{
    if (a == NULL || b == NULL || a->type != b->type ||
        pj_count(a) != pj_count(b))
        return 0;
    if (a->text != NULL || b->text != NULL) {
        if (a->text == NULL || b->text == NULL)
            return 0;
        const char *left = a->text;
        const char *right = b->text;
        if (a->type == PJ_NUMBER) {
            if (!strcmp(left, "-0"))
                left = "0";
            if (!strcmp(right, "-0"))
                right = "0";
        }
        return !strcmp(left, right);
    }
    const pj_value *q = b->child;
    for (const pj_value *p = a->child; p; p = p->next) {
        if (a->type == PJ_OBJECT)
            q = pj_get(b, p->key);
        if (!json_equal(p, q))
            return 0;
        if (a->type != PJ_OBJECT)
            q = q->next;
    }
    return 1;
}

/* Purpose: Compare stored metadata to the command's authoritative exporter.
 * Args: spec and expected are borrowed; neither is changed or retained.
 * Rets: Nonzero for an exact decoded match, zero on drift or any failure.
 */
static int metadata_matches(const cmd_spec_t *spec, const pj_value *expected,
                            int usage_only)
{
    char *data = NULL;
    size_t length = 0;
    FILE *stream = open_memstream(&data, &length);
    if (stream == NULL)
        return 0;
    int status = usage_only ? module_usage_write(stream, spec)
                            : cmd_metadata_write(stream, spec);
    if (fclose(stream))
        status = -1;
    pj_value *actual = status ? NULL : pj_parse(data, length);
    int equal = json_equal(actual, expected);
    pj_free(actual);
    free(data);
    return equal;
}

/* Purpose: Validate/publish all package modules as one host transaction.
 * Args: directory is absolute; record borrows validated metadata;
 *       publish is 0 for preflight, 1 for activation.
 * Rets: Host result: 0 success, 1 restart required, -1 rejection.
 */
static int activate_record(const char *directory, const pkg_record *record,
                           int publish)
{
    char storage[16][4096];
    const char *paths[16], *names[16];
    size_t count = 0;
    for (const pj_value *p = pj_get(record->manifest, "commands")->child;
         p != NULL; p = p->next) {
        if (count == 16)
            return -1;
        int n = snprintf(storage[count], sizeof(storage[count]), "%s/lib/%s.so",
                         directory, p->text);
        if (n < 0 || (size_t)n >= sizeof(storage[count]))
            return -1;
        paths[count] = storage[count];
        const cmd_spec_t *spec =
            host->inspect_command(host->context, paths[count]);
        const pj_value *metadata = pj_get(record->metadata, "commands")->child;
        while (metadata && strcmp(pkg_text(metadata, "name"), p->text))
            metadata = metadata->next;
        int usage_only =
            !strcmp(pj_get(record->manifest, "schema_version")->text, "3");
        if (spec == NULL || !metadata_matches(spec, metadata, usage_only))
            return failure("module metadata differs from authoritative spec");
        names[count++] = p->text;
    }
    return host->activate(host->context, record->name, record->version, paths,
                          names, count, publish);
}

/* Purpose: Remember active identities to hide missing selections safely.
 * Args: name borrows a validated package identity.
 * Rets: Process-lifetime tracking slot, or NULL on bounded capacity.
 */
static observed_package *observe(const char *name)
{
    size_t length = strlen(name);
    if (length >= sizeof(observed[0].name))
        return NULL;
    for (size_t i = 0; i < observed_count; ++i)
        if (!strcmp(observed[i].name, name))
            return &observed[i];
    if (observed_count == 64)
        return NULL;
    observed_package *item = &observed[observed_count++];
    memcpy(item->name, name, length + 1);
    return item;
}

/* Purpose: Refresh discovery through the host API between sequential commands.
 * Args: none.
 * Rets: void; invalid unrelated state is diagnosed and skipped.
 */
void pkg_refresh(void)
{
    if (explicit_only()) {
        size_t allowed = 0;
        for (size_t i = 0; i < observed_count; ++i)
            allowed += observed[i].allowed != 0;
        if (!allowed)
            return;
    }
    const char *home = getenv("HOME");
    /* Optional discovery is disabled for nonabsolute HOME. Commands such as
     * cd retain their own HOME semantics; explicit pkg operations still fail.
     */
    if (home == NULL || home[0] != '/')
        return;
    for (size_t i = 0; i < observed_count; ++i)
        observed[i].seen = 0;
    pkg_root root;
    int opened = pkg_root_open(&root, 0);
    if (opened < 0) {
        failure("optional store unavailable; standard modules remain usable");
        return;
    }
    if (opened == 1)
        goto hidden;
    int active = pkg_child_dir(root.root, ".active", 0, 1);
    if (active < 0) {
        if (errno != ENOENT)
            failure("unsafe .active selection directory; ignored");
        pkg_root_close(&root);
        goto hidden;
    }
    int copy = openat(active, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = copy < 0 ? NULL : fdopendir(copy);
    if (dir == NULL) {
        if (copy >= 0)
            close(copy);
        failure("cannot enumerate active selections");
        close(active);
        pkg_root_close(&root);
        return;
    }
    int scan_failed = 0;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (entry == NULL) {
            scan_failed = errno != 0;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        if (!pkg_name_valid(entry->d_name)) {
            failure("invalid selection entry; ignored");
            continue;
        }
        if (explicit_only()) {
            size_t i = 0;
            while (i < observed_count &&
                   strcmp(observed[i].name, entry->d_name))
                ++i;
            if (i == observed_count || !observed[i].allowed)
                continue;
        }
        observed_package *item = observe(entry->d_name);
        char *version = NULL;
        if (item == NULL ||
            pkg_selection_read(active, entry->d_name, &version)) {
            failure("corrupt active selection; ignored");
            free(version);
            continue;
        }
        item->seen = 1;
        if (!strcmp(item->version, version)) {
            free(version);
            continue;
        }
        pkg_record record = {0};
        char path[4096];
        int result = -1;
        if (pkg_native_lookup(&root, item->name, version, &record, path,
                              stderr) == PKG_RELEASE_FOUND)
            result = activate_record(path, &record, 1);
        if (result == 0) {
            snprintf(item->version, sizeof(item->version), "%s", version);
            item->warned = 0;
        } else if (result == 1) {
            if (!item->warned)
                fprintf(stderr,
                        "pkg: %s selection changed; restart required "
                        "to load %s\n",
                        item->name, version);
            item->warned = 1;
        } else {
            failure("invalid/conflicting selected package; ignored");
        }
        record_free(&record);
        free(version);
    }
    if (closedir(dir))
        scan_failed = 1;
    if (close(active))
        scan_failed = 1;
    if (pkg_root_close(&root))
        scan_failed = 1;
    if (scan_failed) {
        failure("cannot enumerate active selections");
        return;
    }
hidden:
    for (size_t i = 0; i < observed_count; ++i)
        if (!observed[i].seen && (!explicit_only() || observed[i].allowed)) {
            host->hide_package(host->context, observed[i].name);
            observed[i].version[0] = '\0';
            observed[i].warned = 0;
        }
}

typedef struct {
    int active;
    int selected;
} install_selection;

/* Purpose: Check the staged modules before publication, without activation.
 * Args: path and record borrow the staged release.
 * Rets: 0 on acceptance, nonzero on rejection.
 */
static int install_preflight(const char *path, const pkg_record *record)
{
    return activate_record(path, record, 0);
}

/* Purpose: Select the published release under the existing store lock.
 * Args: record borrows the release; context borrows selection state.
 * Rets: 0 on success, -1 on failure.
 */
static int install_select(const pkg_record *record, void *context)
{
    install_selection *selection = context;
    if (selection_write(selection->active, record->name, record->version))
        return -1;
    selection->selected = 1;
    return 0;
}

/* Purpose: Publish an immutable native release, then select it.
 * Args: source borrows a trusted local directory path.
 * Rets: 0 committed, -1 rejected or I/O failure.
 * Notes: A published but unselected release is retained on selection failure.
 */
static int install(const char *source)
{
    pkg_root root = {-1, -1, NULL};
    pkg_record record = {0};
    install_selection selection = {.active = -1};
    const pkg_native_cli_hooks cli = {
        .preflight = install_preflight,
        .select = install_select,
        .context = &selection,
        .sequence = &sequence,
    };
    pkg_native_install_status status = PKG_NATIVE_REJECTED;

    int close_failed;
    int src = pkg_native_source_open(source, &record, stderr);
    if (src < 0)
        goto done;
    /* Reserve bounded tracking before any persistent selection change. */
    observed_package *item = explicit_only() ? observe(record.name) : NULL;
    if ((explicit_only() && item == NULL) || pkg_root_open(&root, 1))
        goto done;
    selection.active = pkg_child_dir(root.root, ".active", 1, 1);
    if (selection.active < 0)
        goto done;
    char *old = NULL;
    int state = pkg_selection_read(selection.active, record.name, &old);
    free(old);
    if (state < 0)
        goto done;
    status = pkg_native_publish(&root, src, &record, &cli, NULL);
    if (selection.selected && item != NULL)
        item->allowed = 1;
done:
    close_failed = src >= 0 && close(src) != 0;
    if (selection.active >= 0 && close(selection.active) != 0)
        close_failed = 1;
    if (pkg_root_close(&root) != 0)
        close_failed = 1;
    int installed = status == PKG_NATIVE_INSTALLED && !close_failed;
    if (installed)
        printf("Installed %s %s\n", record.name, record.version);
    record_free(&record);
    if (installed)
        return 0;
    if (selection.selected)
        return failure("selection committed; close failed; "
                       "inspect pkg info before retry");
    return failure(status == PKG_NATIVE_PUBLISHED_WITH_ERROR
                       ? "release retained; selection failed; "
                         "inspect pkg info before retry"
                       : "install rejected: package/ABI/conflict/state/I/O");
}

/* Purpose: Select an installed version or deactivate while retaining payloads.
 * Args: name is exact; version is validated or NULL to deactivate.
 * Rets: 0 committed, -1 absent/unsafe/conflicting.
 */
static int select_version(const char *name, const char *version)
{
    observed_package *item = explicit_only() ? observe(name) : NULL;
    if (explicit_only() && item == NULL)
        return failure("session package limit reached");
    pkg_root root;
    if (pkg_root_open(&root, 0))
        return failure("package store unavailable");
    pkg_fs_status active_status;
    int active = pkg_child_dir_checked(root.root, ".active", 0, 1,
                                       &active_status);
    int result = -1, committed = 0;
    pkg_record record = {0};
    char path[4096];
    int may_select = active >= 0 ||
                     (version != NULL && active_status == PKG_FS_ABSENT);
    if (may_select &&
        (version == NULL ||
         (pkg_native_lookup(&root, name, version, &record, path, stderr) ==
              PKG_RELEASE_FOUND &&
          !activate_record(path, &record, 0)))) {
        /* The first valid selection after install-only needs a directory. */
        if (active < 0)
            active = pkg_child_dir(root.root, ".active", 1, 1);
        if (active >= 0)
            result = selection_write(active, name, version);
    }
    if (active >= 0) {
        committed = result == 0;
        if (committed && item != NULL) {
            item->allowed = version != NULL;
            if (version == NULL) {
                item->version[0] = '\0';
                item->warned = 0;
            }
        }
        if (close(active))
            result = -1;
    }
    if (pkg_root_close(&root))
        result = -1;
    record_free(&record);
    if (committed && version == NULL)
        host->hide_package(host->context, name);
    if (result)
        return failure(committed
                           ? "selection committed; close failed; "
                             "inspect pkg info before retry"
                           : "selection rejected: missing/unsafe/conflicting "
                             "release");
    if (version)
        printf("Selected %s %s\n", name, version);
    else {
        printf("Removed %s (deactivated; immutable versions retained)\n", name);
    }
    return 0;
}

/* Purpose: Print one native list row using the existing CLI format.
 * Args: row is borrowed; context is the output stream.
 * Rets: 0; the CLI checks output failure after dispatch as before.
 */
static int print_list_row(const pkg_list_row *row, void *context)
{
    fprintf(context, "%s %s %s\n", row->name, row->version,
            pkg_selection_text(row->selection));
    return 0;
}

/* Purpose: Show detailed information for one matched release.
 * Args: row/record are borrowed; context is the output stream.
 * Rets: 0; the CLI checks output failure after dispatch.
 */
static int print_info(const pkg_list_row *row, const pkg_record *record,
                      void *context)
{
    FILE *out = context;
    print_list_row(row, out);
    fprintf(out, "Description: %s\nCommands:", record->description);
    const pj_value *names = pj_get(record->manifest, "commands");
    for (const pj_value *p = names->child; p; p = p->next)
        fprintf(out, " %s", p->text);
    fputc('\n', out);
    return 0;
}

/* Purpose: Use the host provider, or the same source on earlier hosts.
 * Args: request is the normalized list request.
 * Rets: Operation status.
 */
static int run_list(pkg_list_request request)
{
    if (host->size >= offsetof(aishell_host_v1, pkg_list) +
                          sizeof(host->pkg_list) && host->pkg_list)
        return host->pkg_list(host->context, request, print_list_row, stdout,
                              stderr);
    return pkg_list_run(NULL, request, print_list_row, stdout, stderr);
}

/* Purpose: Print the local shared-module package grammar and trust boundary.
 * Args: out is borrowed.
 * Rets: void.
 */
void module_pkg_usage(FILE *out)
{
    fprintf(out, "Usage: %s\n       pkg info NAME\n"
            "       pkg install [--] DIRECTORY\n"
            "       pkg use NAME VERSION\n       pkg remove [--] NAME\n"
            "Local trusted schema-2/3 .so packages only; no downloads.\n"
            "Install selects a new immutable version and retains old versions.\n"
            "Use selects a retained version for rollback. Loaded replacements\n"
            "require shell restart. Remove hides commands, retains versions.\n"
            "Native modules run in this process, not in a sandbox.\n"
            "Executable-only schema-1 packages are explicitly unsupported.\n",
            pkg_list_usage);
}

/* Purpose: Dispatch exact local package alternatives with borrowed argv.
 * Args: argc/argv borrow invocation tokens through this call only.
 * Rets: 0 success, 1 state/validation/I/O failure, 2 syntax.
 */
int module_pkg_run(int argc, char **argv)
{
    if (argc < 1 || argv == NULL)
        return 2;
    for (int i = 0; i < argc; ++i)
        if (argv[i] == NULL)
            return 2;
    int status = -1;
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        module_pkg_usage(stdout);
        status = 0;
    } else if (argc >= 2 && !strcmp(argv[1], pkg_list_verb)) {
        pkg_list_request request;
        if (pkg_list_normalize((size_t)(argc - 2), &request))
            goto syntax;
        status = run_list(request);
    } else if (argc == 3 && !strcmp(argv[1], "info") &&
               pkg_name_valid(argv[2])) {
        status = pkg_inventory_walk(argv[2], print_info, stdout, stderr);
    } else if (argc == 4 && !strcmp(argv[1], "use") &&
               pkg_name_valid(argv[2]) && pkg_native_version_valid(argv[3])) {
        status = select_version(argv[2], argv[3]);
    } else if (argc >= 3 && argc <= 4 &&
               (!strcmp(argv[1], "install") || !strcmp(argv[1], "remove"))) {
        if (argc == 4 && strcmp(argv[2], "--"))
            goto syntax;
        const char *operand = argv[argc - 1];
        if (!*operand || (argc == 3 && *operand == '-'))
            goto syntax;
        if (!strcmp(argv[1], "install"))
            status = install(operand);
        else if (pkg_name_valid(operand))
            status = select_version(operand, NULL);
        else
            goto syntax;
    } else {
        goto syntax;
    }
    if (!status &&
        (!explicit_only() || (argc >= 3 && (!strcmp(argv[1], "install") ||
                                            !strcmp(argv[1], "use") ||
                                            !strcmp(argv[1], "remove")))))
        pkg_refresh();
    if (fflush(stdout) || ferror(stdout)) {
        clearerr(stdout);
        failure("output failed; a reported mutation may be committed");
        return 1;
    }
    return status ? 1 : 0;
syntax:
    fputs("pkg: invalid arguments; use pkg --help\n", stderr);
    return 2;
}
