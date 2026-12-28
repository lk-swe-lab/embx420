#define _GNU_SOURCE
#include "module_abi.h"   /* Public host callbacks only. */
#include "pkg_inventory.h" /* Native inventory and pkg list API. */
#include "pkg_native.h"   /* Native lookup and publication. */
#include "pkg_record.h"   /* record_free. */
#include "pkg_selection_core.h" /* Native checks and selection writes. */
#include "pkg_fs.h"       /* No-follow filesystem and root locking. */
#include <argtable3.h>    /* Argument constructors, parsing, and cleanup. */
#include <dirent.h>       /* fdopendir, readdir, closedir. */
#include <errno.h>        /* errno, ENOENT, EEXIST. */
#include <fcntl.h>        /* openat, O_*. */
#include <getopt.h>       /* optarg, optind, opterr, optopt. */
#include <stdlib.h>       /* free, getenv. */
#include <string.h>       /* strcmp, strlen, strncmp, memcpy. */
#include <unistd.h>       /* close. */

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

/* Purpose: Detect the optional explicit-host transaction adapter.
 * Args: none.
 * Rets: Nonzero when the provider is available.
 */
static int shared_selection(void)
{
    return explicit_only() &&
           host->size >= offsetof(aishell_host_v1, pkg_select) +
                             sizeof(host->pkg_select) &&
           host->pkg_select != NULL;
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

/* Purpose: Validate/publish all package modules as one host transaction.
 * Args: directory is absolute; record borrows validated metadata;
 *       publish is 0 for preflight, 1 for activation.
 * Rets: Host result: 0 success, 1 restart required, -1 rejection.
 */
static int activate_record(const char *directory, const pkg_record *record,
                           int publish)
{
    pkg_checked_modules modules;
    int result = pkg_check_modules(host, directory, record, &modules);
    if (result == -2)
        return failure("module metadata differs from authoritative spec");
    if (result)
        return -1;
    return host->activate(host->context, record->name, record->version,
                          modules.paths, modules.names, modules.count, publish);
}

/* Purpose: Find a tracked package without changing session state.
 * Args: name borrows a validated identity. Rets: Slot or NULL.
 */
static observed_package *find_observed(const char *name)
{
    for (size_t i = 0; i < observed_count; ++i)
        if (!strcmp(observed[i].name, name))
            return &observed[i];
    return NULL;
}

/* Purpose: Check capacity or remember an active package identity.
 * Args: name is validated; record adds an absent identity only if true.
 * Rets: Existing or available slot, or NULL at the limit. A free slot
 *       returned without recording must not be read or used later.
 */
static observed_package *observe(const char *name, int record)
{
    observed_package *item = find_observed(name);
    if (item != NULL)
        return item;
    size_t length = strlen(name);
    if (length >= sizeof(observed[0].name) || observed_count == 64)
        return NULL;
    item = &observed[observed_count];
    if (record) {
        memcpy(item->name, name, length + 1);
        ++observed_count;
    }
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
        if (!strncmp(entry->d_name, ".selection-", 11))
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
        observed_package *item = observe(entry->d_name, 1);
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
    int pending;
    const aishell_pkg_install_routes *routes;
    void *ticket;
} install_selection;

/* Purpose: Check the staged modules before publication, without activation.
 * Args: path/record borrow staged release; root/leaf locate final release;
 *       context borrows selection state.
 * Rets: 0 on acceptance, nonzero on rejection.
 */
static int install_preflight(const char *path, const char *root,
                             const char *leaf, const pkg_record *record,
                             void *context)
{
    install_selection *selection = context;
    if (selection->routes == NULL)
        return activate_record(path, record, 0);
    pkg_checked_modules modules;
    int checked = pkg_check_modules(host, path, record, &modules);
    if (checked == -2)
        return failure("module metadata differs from authoritative spec");
    if (checked)
        return -1;
    for (size_t i = 0; i < modules.count; ++i)
        if (strcmp(modules.specs[i]->name, modules.names[i]))
            return -1;
    int prepared = selection->routes->prepare(record->name, record->version,
                        root, leaf, modules.specs, modules.count,
                        &selection->ticket);
    if (prepared <= 0)
        return prepared;
    selection->pending = 1;
    return host->activate(host->context, record->name, record->version,
                          modules.paths, modules.names, modules.count, 0);
}

/* Purpose: Select the published release under the existing store lock.
 * Args: record borrows the release; context borrows selection state.
 * Rets: 0 on success, -1 on failure.
 */
static int install_select(const pkg_record *record, void *context)
{
    install_selection *selection = context;
    if (pkg_selection_write(selection->active, record->name, record->version,
                            &sequence))
        return -1;
    selection->selected = 1;
    if (selection->ticket != NULL) {
        selection->routes->finish(selection->ticket, 1);
        selection->ticket = NULL;
    }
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
        .mark_owned = host->size >= offsetof(aishell_host_v1, pkg_remove) +
                                    sizeof(host->pkg_remove) &&
                      host->pkg_remove != NULL,
    };
    pkg_native_install_status status = PKG_NATIVE_REJECTED;

    int close_failed;
    int src = pkg_native_source_open(source, &record, stderr);
    if (src < 0)
        goto done;
    if (host->size >= offsetof(aishell_host_v1, pkg_retired) +
                      sizeof(host->pkg_retired) && host->pkg_retired &&
        host->pkg_retired(record.name, record.version)) {
        failure("release retired in this process; restart required");
        goto done;
    }
    /* Check capacity before selection, but record only a committed change. */
    int shared = shared_selection();
    int track = explicit_only() && !shared;
    if (shared && host->size >= offsetof(aishell_host_v1, pkg_install_routes) +
                                sizeof(host->pkg_install_routes))
        selection.routes = host->pkg_install_routes;
    if ((track && observe(record.name, 0) == NULL) || pkg_root_open(&root, 1))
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
    if (selection.selected && track)
        observe(record.name, 1)->allowed = 1;
    if (selection.selected && selection.pending)
        fprintf(stderr, "pkg: %s selection changed; restart required "
                        "to load %s\n", record.name, record.version);
    if (status == PKG_NATIVE_INSTALLED && shared && selection.routes == NULL) {
        pkg_record retained = {0};
        char path[4096];
        int loaded = -1;
        if (pkg_native_lookup(&root, record.name, record.version, &retained,
                              path, stderr) == PKG_RELEASE_FOUND)
            loaded = activate_record(path, &retained, 1);
        if (loaded == 1)
            fprintf(stderr, "pkg: %s selection changed; restart required "
                            "to load %s\n", record.name, record.version);
        else if (loaded)
            failure("invalid/conflicting selected package; ignored");
        record_free(&retained);
    }
done:
    if (selection.routes != NULL && selection.ticket != NULL)
        selection.routes->finish(selection.ticket, 0);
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
    if (shared_selection()) {
        if (host->pkg_select(name, version))
            return -1;
        if (version)
            printf("Selected %s %s\n", name, version);
        else
            printf("Removed %s (deactivated; immutable versions retained)\n",
                   name);
        return 0;
    }
    int track = explicit_only();
    if (track && version != NULL && observe(name, 0) == NULL)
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
            result = pkg_selection_write(active, name, version, &sequence);
    }
    if (active >= 0) {
        committed = result == 0;
        if (committed && track && version != NULL)
            observe(name, 1)->allowed = 1;
        else if (committed && track) {
            observed_package *item = find_observed(name);
            if (item != NULL) {
                item->allowed = 0;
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
    fputs("\nOwned paths (relative to package):\n  pkg.json\n", out);
    const pj_value *files = pj_get(record->manifest, "files");
    for (const pj_value *p = files->child; p; p = p->next)
        fprintf(out, "  %s\n", p->text);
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

typedef enum { NO_OPERAND, NAME, VERSION, DIRECTORY } pkg_operand;
typedef enum { LIST, INFO, INSTALL, USE, REMOVE_EXACT, DEACTIVATE, HELP }
    pkg_action;

typedef struct {
    const char *verb;
    pkg_operand operands[2];
    int boundary;
} pkg_form;

static const pkg_form forms[] = {
    [LIST] = {pkg_list_verb, {NO_OPERAND, NO_OPERAND}, 0},
    [INFO] = {"info", {NAME, NO_OPERAND}, 0},
    [INSTALL] = {"install", {DIRECTORY, NO_OPERAND}, 1},
    [USE] = {"use", {NAME, VERSION}, 0},
    [REMOVE_EXACT] = {"remove", {NAME, VERSION}, 0},
    [DEACTIVATE] = {"remove", {NAME, NO_OPERAND}, 1},
    [HELP] = {NULL, {NO_OPERAND, NO_OPERAND}, 0},
};
static const char *const operand_labels[] = {
    [NAME] = "NAME", [VERSION] = "VERSION", [DIRECTORY] = "DIRECTORY",
};
static const char short_help[] = "-h";
static const char long_help[] = "--help";

/* Purpose: Print native pkg syntax from the same forms used for parsing.
 * Args: out is a borrowed stream.
 * Rets: void.
 */
void module_pkg_usage(FILE *out)
{
    for (pkg_action action = LIST; action <= HELP; ++action) {
        const pkg_form *form = &forms[action];
        fprintf(out, "%spkg ", action == LIST ? "Usage: " : "       ");
        if (action == HELP)
            fprintf(out, "%s | %s", short_help, long_help);
        else {
            fputs(form->verb, out);
            if (form->boundary)
                fputs(" [--]", out);
            for (size_t i = 0; i < 2 && form->operands[i]; ++i)
                fprintf(out, " %s", operand_labels[form->operands[i]]);
            if (action == DEACTIVATE)
                fputs("  (deactivate only)", out);
        }
        fputc('\n', out);
    }
    fputs("Local trusted schema-2/3 .so packages only; no downloads.\n"
          "Info lists owned paths relative to each installed package.\n"
          "Install selects a new immutable version and retains old versions.\n"
          "Use selects a retained version for rollback. Loaded replacements\n"
          "require shell restart. Exact remove deletes an inactive version.\n"
          "Native modules run in this process, not in a sandbox.\n"
          "Executable-only schema-1 packages are explicitly unsupported.\n",
          out);
}

/* Purpose: Check the value of one parsed operand.
 * Args: kind selects the validation rule; value is borrowed.
 * Rets: Nonzero if valid.
 */
static int operand_valid(pkg_operand kind, const char *value)
{
    switch (kind) {
    case NAME:
        return pkg_name_valid(value);
    case VERSION:
        return pkg_native_version_valid(value);
    case DIRECTORY:
        return *value != '\0';
    default:
        return 0;
    }
}

/* Purpose: Parse a matching verb or exact help flag with Argtable3.
 * Args: action selects the form; argc/argv are validated borrowed tokens;
 *       operands receives borrowed values on success.
 * Rets: 0 match, 1 allocation failure, 2 no match.
 * Notes: Parse a private argv. Preserve the public getopt variables.
 */
static int parse_form(pkg_action action, int argc, char **argv,
                      const char **operands)
{
    const pkg_form *form = &forms[action];
    char boundary[] = "--";
    char *copy[5] = {argv[0], boundary};
    void *table[3] = {0};
    struct arg_str *fields[2] = {0};
    size_t n = 0;
    int count = 2;
    if (action == HELP) {
        if (argc != 2 || (strcmp(argv[1], short_help) &&
                          strcmp(argv[1], long_help)))
            return 2;
        copy[1] = argv[1];
        table[n++] = arg_lit1(short_help + 1, long_help + 2, NULL);
    } else {
        if (strcmp(argv[1], form->verb))
            return 2;
        int first = 2;
        if (first < argc && argv[first][0] == '-') {
            if (!form->boundary || strcmp(argv[first], boundary))
                return 2;
            ++first;
        }
        /* The private delimiter keeps all operands positional, including
         * paths that start with '-', in both getopt modes. */
        for (int i = first; i < argc; ++i)
            copy[count++] = argv[i];
        for (; n < 2 && form->operands[n]; ++n) {
            fields[n] = arg_str1(NULL, NULL, operand_labels[form->operands[n]],
                                 NULL);
            table[n] = fields[n];
        }
    }
    table[n] = arg_end(1);
    int status = 1;
    if (arg_nullcheck(table) == 0) {
        char *saved_optarg = optarg;
        int saved_optind = optind, saved_opterr = opterr, saved_optopt = optopt;
        status = arg_parse(count, copy, table) == 0 ? 0 : 2;
        optarg = saved_optarg;
        optind = saved_optind;
        opterr = saved_opterr;
        optopt = saved_optopt;
        if (status == 0 && action != HELP)
            for (size_t i = 0; i < n; ++i) {
                operands[i] = fields[i]->sval[0];
                if (!operand_valid(form->operands[i], operands[i])) {
                    status = 2;
                    break;
                }
            }
    }
    arg_freetable(table, n + 1);
    return status;
}

/* Purpose: Execute a parsed native package request.
 * Args: action selects the operation; operands borrows validated values.
 * Rets: 0 success, nonzero operational failure.
 */
static int dispatch(pkg_action action, const char **operands)
{
    switch (action) {
    case LIST:
        return run_list(PKG_LIST_EMPTY);
    case INFO:
        return pkg_inventory_walk(operands[0], print_info, stdout, stderr);
    case INSTALL:
        return install(operands[0]);
    case USE:
        return select_version(operands[0], operands[1]);
    case REMOVE_EXACT: {
        if (host->size < offsetof(aishell_host_v1, pkg_remove) +
                             sizeof(host->pkg_remove) || !host->pkg_remove)
            return failure("exact removal needs the current aishell host");
        int status = host->pkg_remove(operands[0], operands[1]);
        if (!status)
            printf("Removed %s %s\n", operands[0], operands[1]);
        return status;
    }
    case DEACTIVATE:
        return select_version(operands[0], NULL);
    case HELP:
        module_pkg_usage(stdout);
        return 0;
    }
    return 1;
}

/* Purpose: Parse and dispatch native pkg without changing caller arguments.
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
    if (argc < 2 || argc > 4)
        goto syntax;
    for (pkg_action action = LIST; action <= HELP; ++action) {
        const char *operands[2] = {0};
        int status = parse_form(action, argc, argv, operands);
        if (status == 2)
            continue;
        if (status == 1) {
            failure("argument allocation failed");
            return 1;
        }
        status = dispatch(action, operands);
        if (!status && !shared_selection() &&
            (!explicit_only() || action == INSTALL || action == USE ||
             action == REMOVE_EXACT || action == DEACTIVATE))
            pkg_refresh();
        if (fflush(stdout) || ferror(stdout)) {
            clearerr(stdout);
            failure("output failed; a reported mutation may be committed");
            return 1;
        }
        return status ? 1 : 0;
    }
syntax:
    fputs("pkg: invalid arguments; use pkg --help\n", stderr);
    return 2;
}
