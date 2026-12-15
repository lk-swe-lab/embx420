#define _GNU_SOURCE
#include "module_runtime.h" /* Host ABI and lifecycle. */
#include "registry.h"       /* Compatibility registry facade. */
#include <dirent.h>         /* scandir, alphasort, dirent. */
#include <dlfcn.h>          /* dlopen, dlsym, dlerror, dlclose, RTLD_*. */
#include <stdio.h>          /* fprintf, stderr, snprintf. */
#include <stdlib.h>         /* free, strdup allocation. */
#include <string.h>         /* strcmp, strlen, strrchr, strdup, memcpy. */
#include <unistd.h>         /* readlink. */
#include <sys/stat.h>      /* stat, fstat and physical payload identity. */
#include <stdatomic.h>      /* atomic_int, atomic_load, atomic_store. */

enum { COMMAND_LIMIT = 512, HANDLE_LIMIT = 2048 };
typedef struct {
    const cmd_spec_t *spec;
    char *package;
    char *version;
    char *path;
    int visible;
    module_origin origin;
} command_slot;
static command_slot slots[COMMAND_LIMIT];
static size_t slot_count;
static void *handles[HANDLE_LIMIT];
static size_t handle_count;
static struct {
    char *path;
    size_t handle_index;
    dev_t device;
    ino_t inode;
    int retired;
} mappings[HANDLE_LIMIT];
static size_t mapping_count;
static module_retirement retired[HANDLE_LIMIT];
static size_t retired_count;
static const aishell_module_v1 *observed[HANDLE_LIMIT];
static const aishell_execution_v1 *executions[HANDLE_LIMIT];
static atomic_int workers;
static atomic_int legacy_depth;
static struct {
    char *name;
    char *path;
} externals[64];
static size_t external_count;

/* Purpose: Find an explicitly trusted executable, never search PATH.
 * Args: name is borrowed. Rets: session-owned absolute path or NULL.
 */
const char *module_runtime_external(const char *name)
{
    for (size_t i = 0; i < external_count; ++i)
        if (!strcmp(name, externals[i].name))
            return externals[i].path;
    return NULL;
}

/* Purpose: Register one explicit NAME=/absolute/path mapping.
 * Args: mapping is borrowed. Rets: zero registered, 2 rejected.
 */
int module_runtime_external_add(const char *mapping)
{
    if (atomic_load(&workers) || external_count == 64)
        return 2;
    const char *equal = strchr(mapping, '=');
    if (equal == NULL || equal == mapping || equal - mapping > 60 ||
        equal[1] != '/' || mapping[0] < 'a' || mapping[0] > 'z')
        return 2;
    for (const char *p = mapping; p < equal; ++p)
        if (!(*p >= 'a' && *p <= 'z') && !(*p >= '0' && *p <= '9') && *p != '-')
            return 2;
    char *name = strndup(mapping, (size_t)(equal - mapping));
    char *path = strdup(equal + 1);
    if (name == NULL || path == NULL || find_command(name) ||
        module_runtime_external(name)) {
        free(name);
        free(path);
        return 2;
    }
    externals[external_count].name = name;
    externals[external_count++].path = path;
    return 0;
}
static void (*refreshers[COMMAND_LIMIT])(void);
static size_t refresh_count;
static int previous_status;
static int stopped;
static int initialized;
static int explicit_selection;

/* Purpose: Set session discovery policy. Args: enabled. Rets: void. */
void module_runtime_set_explicit(int enabled)
{
    explicit_selection = enabled != 0;
}

/* Purpose: Query session policy. Args: none. Rets: explicit-only flag. */
int module_runtime_is_explicit(void) { return explicit_selection; }

/* Purpose: Adapt policy query. Args: reserved context. Rets: policy flag. */
static int api_explicit(void *context)
{
    (void)context;
    return explicit_selection;
}

/* Purpose: Look up a visible command without transferring ownership.
 * Args: name is borrowed or NULL.
 * Rets: Process-lifetime specification or NULL.
 */
const cmd_spec_t *find_command(const char *name)
{
    if (name != NULL)
        for (size_t i = 0; i < slot_count; ++i)
            if (slots[i].visible && !strcmp(slots[i].spec->name, name))
                return slots[i].spec;
    return NULL;
}

/* Purpose: Validate the mandatory fields of one command.
 * Args: spec borrows trusted native descriptor storage.
 * Rets: Nonzero when structurally valid.
 */
static int valid_spec(const cmd_spec_t *spec)
{
    if (spec == NULL || spec->name == NULL || !*spec->name ||
        strlen(spec->name) > 60 || spec->summary == NULL || spec->run == NULL ||
        spec->print_usage == NULL)
        return 0;
    for (const char *p = spec->name; *p; ++p)
        if (!(*p >= 'a' && *p <= 'z') && !(*p >= '0' && *p <= '9') && *p != '-')
            return 0;
    return spec->name[0] >= 'a' && spec->name[0] <= 'z';
}

/* Purpose: Support isolated host-parser tests using borrowed static specs.
 * Args: spec lives for the whole process.
 * Rets: 0 registered, -1 invalid/conflict/full.
 */
int register_command(const cmd_spec_t *spec)
{
    if (atomic_load(&workers) || !valid_spec(spec) ||
        module_runtime_external(spec->name))
        return -1;
    const cmd_spec_t *old = find_command(spec->name);
    if (old != NULL)
        return old == spec ? 0 : -1;
    if (slot_count == COMMAND_LIMIT)
        return -1;
    slots[slot_count++] = (command_slot){.spec = spec, .visible = 1};
    return 0;
}

/* Purpose: Visit visible specs sequentially without retaining visitor state.
 * Args: callback and userdata borrow the caller's storage.
 * Rets: void.
 */
void for_each_command(void (*callback)(const cmd_spec_t *, void *),
                      void *userdata)
{
    if (callback != NULL)
        for (size_t i = 0; i < slot_count; ++i)
            if (slots[i].visible)
                callback(slots[i].spec, userdata);
}

/* Purpose: Adapt lookup to the versioned context-bearing host ABI.
 * Args: context is reserved; name is borrowed.
 * Rets: Borrowed visible specification or NULL.
 */
static const cmd_spec_t *api_find(void *context, const char *name)
{
    (void)context;
    return find_command(name);
}

/* Purpose: Adapt enumeration to the host ABI.
 * Args: context is reserved; callback/userdata are borrowed.
 * Rets: void.
 */
static void api_each(void *context,
                     void (*callback)(const cmd_spec_t *, void *), void *data)
{
    (void)context;
    for_each_command(callback, data);
}

/* Purpose: Request orderly loop termination without exiting inside a module.
 * Args: context is reserved.
 * Rets: void.
 */
static void api_exit(void *context)
{
    (void)context;
    if (!atomic_load(&workers))
        stopped = 1;
}

/* Purpose: Return the last dispatch status to process-state modules.
 * Args: context is reserved.
 * Rets: Previous command status.
 */
static int api_previous(void *context)
{
    (void)context;
    return previous_status;
}

/* Purpose: Hide commands without invalidating any mapped callback.
 * Args: context is reserved; package is an exact borrowed identity.
 * Rets: void.
 */
static void api_hide(void *context, const char *package)
{
    (void)context;
    if (atomic_load(&workers))
        return;
    for (size_t i = 0; i < slot_count; ++i)
        if (slots[i].package != NULL && !strcmp(slots[i].package, package))
            slots[i].visible = 0;
}

/* Purpose: Count retained path observations, not published command routes.
 * Args: none. Rets: Number of process-lifetime borrowed path records.
 */
size_t module_runtime_observation_count(void)
{
    return mapping_count;
}

/* Purpose: Read one retained path, including failed descriptor validation.
 * Args: index selects a record; valid optionally receives ABI validation state.
 * Rets: Borrowed path until process exit, or NULL for an invalid index.
 * Notes: Paths record loader input spelling, not physical file identity.
 */
const char *module_runtime_observation_path(size_t index, int *valid)
{
    if (valid != NULL)
        *valid = index < mapping_count &&
                 observed[mappings[index].handle_index] != NULL;
    return index < mapping_count ? mappings[index].path : NULL;
}

/* Purpose: Detect a retained native observation at an exact path spelling.
 * Args: path is borrowed or NULL. Rets: Nonzero for a retained observation.
 * Notes: This does not resolve aliases or prove that current bytes are mapped.
 */
int module_runtime_path_mapped(const char *path)
{
    if (path != NULL)
        for (size_t i = 0; i < mapping_count; ++i)
            if (!strcmp(path, mappings[i].path))
                return 1;
    return 0;
}

/* Purpose: Refuse retired release-directory aliases before native loading.
 * Args: absolute path is borrowed. Rets: Nonzero for retired or unclear ancestry.
 */
static int retired_ancestor(const char *path)
{
    if (retired_count == 0)
        return 0;
    char parent[4096];
    size_t length = strlen(path);
    if (length >= sizeof(parent))
        return 1;
    memcpy(parent, path, length + 1);
    char *slash;
    while ((slash = strrchr(parent, '/')) != NULL && slash != parent) {
        *slash = '\0';
        struct stat st;
        if (stat(parent, &st))
            return 1;
        for (size_t i = 0; i < retired_count; ++i)
            if (st.st_dev == retired[i].device && st.st_ino == retired[i].inode)
                return 1;
    }
    return 0;
}

/* Purpose: Load and validate one trusted native descriptor before publication.
 * Args: path is absolute; descriptor borrows result; quiet skips diagnostics.
 * Rets: 0 valid, -1 missing symbol, invalid ABI or resource failure.
 * Notes: Retain even unpublished handles; never recycle dlopen path identities.
 */
static int inspect_module(const char *path,
                          const aishell_module_v1 **descriptor, int quiet)
{
    if (atomic_load(&workers) || path == NULL || path[0] != '/')
        return -1;
    struct stat payload;
    if (stat(path, &payload) || !S_ISREG(payload.st_mode) ||
        retired_ancestor(path))
        return -1;
    for (size_t i = 0; i < retired_count; ++i) {
        size_t n = strlen(retired[i].directory);
        if (!strncmp(path, retired[i].directory, n) && path[n] == '/')
            return -1;
    }
    for (size_t i = 0; i < mapping_count; ++i)
        if ((mappings[i].retired && mappings[i].device == payload.st_dev &&
             mappings[i].inode == payload.st_ino) ||
            (!strcmp(path, mappings[i].path) &&
             (mappings[i].retired || mappings[i].device != payload.st_dev ||
              mappings[i].inode != payload.st_ino)))
            return -1;
    char *saved_path = NULL;
    if (!module_runtime_path_mapped(path)) {
        if (mapping_count == HANDLE_LIMIT ||
            (saved_path = strdup(path)) == NULL)
            return -1;
    }
    int flags = RTLD_NOW | RTLD_LOCAL;
    if (handle_count == HANDLE_LIMIT)
        flags |= RTLD_NOLOAD;
    void *handle = dlopen(path, flags);
    if (handle == NULL) {
        free(saved_path);
        if (!quiet)
            fprintf(stderr, "aishell: module %s: %s\n", path, dlerror());
        return -1;
    }
    for (size_t i = 0; i < handle_count; ++i) {
        if (handles[i] != handle)
            continue;
        if (saved_path != NULL) {
            mappings[mapping_count].device = payload.st_dev;
            mappings[mapping_count].inode = payload.st_ino;
            mappings[mapping_count].path = saved_path;
            mappings[mapping_count++].handle_index = i;
        }
        /* Drop only the extra reference. The original stays pinned. */
        int closed = dlclose(handle);
        if (closed || observed[i] == NULL)
            goto invalid;
        *descriptor = observed[i];
        return 0;
    }
    if (handle_count == HANDLE_LIMIT) {
        free(saved_path);
        dlclose(handle);
        return -1;
    }
    size_t observation = handle_count++;
    handles[observation] = handle;
    if (saved_path != NULL) {
        mappings[mapping_count].device = payload.st_dev;
        mappings[mapping_count].inode = payload.st_ino;
        mappings[mapping_count].path = saved_path;
        mappings[mapping_count++].handle_index = observation;
    }
    void *symbol = dlsym(handle, AISHELL_ENTRY);
    aishell_entry_v1 entry = NULL;
    if (sizeof(entry) != sizeof(symbol) || symbol == NULL)
        goto invalid;
    memcpy(&entry, &symbol, sizeof(entry));
    const aishell_module_v1 *d = entry(module_runtime_api());
    if (d == NULL || d->size < sizeof(*d) || d->version != AISHELL_ABI_V1 ||
        d->spec_size != sizeof(cmd_spec_t) || d->command_count == 0 ||
        d->command_count > 16 || d->commands == NULL)
        goto invalid;
    for (size_t i = 0; i < d->command_count; ++i) {
        if (!valid_spec(d->commands[i]))
            goto invalid;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(d->commands[i]->name, d->commands[j]->name))
                goto invalid;
    }
    symbol = dlsym(handle, AISHELL_EXECUTION_ENTRY);
    const aishell_execution_v1 *extension = NULL;
    if (symbol != NULL) {
        aishell_execution_entry_fn execution = NULL;
        if (sizeof(execution) != sizeof(symbol))
            goto invalid;
        memcpy(&execution, &symbol, sizeof(execution));
        extension = execution();
        if (extension == NULL || extension->size < sizeof(*extension) ||
            extension->version != AISHELL_EXECUTION_V1 ||
            extension->count == 0 || extension->count > d->command_count ||
            extension->commands == NULL)
            goto invalid;
        for (size_t i = 0; i < extension->count; ++i) {
            const aishell_worker_v1 *w = &extension->commands[i];
            if (w->size != sizeof(*w) || w->name == NULL ||
                w->prepare == NULL || w->run == NULL || w->destroy == NULL)
                goto invalid;
            size_t j = 0;
            while (j < d->command_count &&
                   strcmp(w->name, d->commands[j]->name))
                ++j;
            if (j == d->command_count)
                goto invalid;
            for (j = 0; j < i; ++j)
                if (!strcmp(w->name, extension->commands[j].name))
                    goto invalid;
        }
    }
    observed[observation] = d;
    executions[observation] = extension;
    *descriptor = d;
    return 0;
invalid:
    if (!quiet)
        fprintf(stderr, "aishell: module %s: invalid entry/ABI/descriptor\n",
                path);
    return -1;
}

/* Purpose: Preserve diagnostic inspection for the legacy loading paths.
 * Args: path is absolute; descriptor receives a borrowed result.
 * Rets: 0 valid, -1 rejected.
 */
static int inspect(const char *path, const aishell_module_v1 **descriptor)
{
    return inspect_module(path, descriptor, 0);
}

/* Purpose: Inspect a trusted module without host diagnostics or publication.
 * Args: context is reserved; path is an absolute library path.
 * Rets: Borrowed single-command spec, or NULL on rejection.
 */
const cmd_spec_t *module_runtime_inspect_quiet(void *context, const char *path)
{
    (void)context;
    const aishell_module_v1 *descriptor;
    if (inspect_module(path, &descriptor, 1) || descriptor->command_count != 1)
        return NULL;
    return descriptor->commands[0];
}

/* Purpose: Apply a prepared change, or discard its unpublished allocations.
 * Args: change owns reservations; commit selects publication or discard.
 * Rets: void.
 */
void module_runtime_finish_package(module_package_change *change, int commit)
{
    if (change->owner != NULL && commit) {
        for (size_t i = 0; i < change->count; ++i)
            slots[slot_count++] = (command_slot){change->specs[i],
                change->owner, change->version, change->paths[i], 1,
                change->origin};
    } else if (commit) {
        for (size_t i = 0; i < change->count; ++i)
            slots[change->indices[i]].visible = change->visible;
    } else {
        for (size_t i = 0; i < change->count; ++i)
            free(change->paths[i]);
        free(change->version);
        free(change->owner);
    }
    *change = (module_package_change){0};
}

/* Purpose: Reserve identity and provenance for a new command set.
 * Args: change is empty; identity, paths and specs are borrowed; count > 0.
 * Rets: 0 prepared, -1 if allocation fails.
 */
static int reserve_package(module_package_change *change, const char *package,
                           const char *version, const char *const *paths,
                           const cmd_spec_t *const *specs, size_t count)
{
    change->owner = strdup(package);
    change->version = strdup(version);
    change->count = count;
    if (change->owner == NULL || change->version == NULL)
        goto failed;
    for (size_t i = 0; i < count; ++i) {
        change->specs[i] = specs[i];
        change->paths[i] = strdup(paths[i]);
        if (change->paths[i] == NULL)
            goto failed;
    }
    return 0;
failed:
    module_runtime_finish_package(change, 0);
    return -1;
}

/* Purpose: Prepare exact visibility without changing the registry.
 * Args: change is empty; identity, paths and validated specs are borrowed.
 * Rets: 0 prepared, 1 different payload mapped, -1 rejected.
 */
int module_runtime_prepare_exact(module_package_change *change,
                                 const char *package, const char *version,
                                 const char *const *paths,
                                 const cmd_spec_t *const *specs, size_t count,
                                 module_origin origin)
{
    if (atomic_load(&workers) || count == 0 || count > 16)
        return -1;
    if (module_runtime_retired(package, version))
        return 1;
    change->origin = origin;
    size_t matched[16], loaded = 0;
    for (size_t i = 0; i < slot_count; ++i) {
        if (slots[i].package == NULL || strcmp(slots[i].package, package))
            continue;
        if (slots[i].origin != origin || strcmp(slots[i].version, version))
            return 1;
        size_t j = 0;
        while (j < count && (slots[i].spec != specs[j] ||
                             strcmp(slots[i].path, paths[j])))
            ++j;
        if (j == count || loaded == count)
            return 1;
        matched[loaded++] = i;
    }
    if (loaded != 0 && loaded != count)
        return 1;
    for (size_t i = 0; i < count; ++i) {
        const cmd_spec_t *old = find_command(specs[i]->name);
        if (module_runtime_external(specs[i]->name) ||
            (old != NULL && (loaded == 0 || old != specs[i])))
            return -1;
    }
    if (loaded == 0)
        return slot_count + count > COMMAND_LIMIT ? -1 :
            reserve_package(change, package, version, paths, specs, count);
    change->visible = 1;
    change->count = loaded;
    memcpy(change->indices, matched, loaded * sizeof(matched[0]));
    return 0;
}

/* Purpose: Match the library suffix of a registered command route.
 * Args: slot and suffix after the package directory are borrowed.
 * Rets: 1 if the suffix matches, 0 otherwise.
 */
static int route_command_suffix(const command_slot *slot, const char *suffix)
{
    if (strncmp(suffix, "/lib/", 5))
        return 0;
    const char *leaf = suffix + 5;
    size_t name_length = strlen(slot->spec->name);
    return !strncmp(leaf, slot->spec->name, name_length) &&
           !strcmp(leaf + name_length, ".so");
}

/* Purpose: Match the command route under an exact package directory.
 * Args: slot is a registered route; directory is the package directory.
 * Rets: 1 if the path matches, 0 otherwise.
 */
static int route_from(const command_slot *slot, const char *directory)
{
    size_t length = strlen(directory);
    return !strncmp(slot->path, directory, length) &&
           route_command_suffix(slot, slot->path + length);
}

/* Purpose: Detect a restart boundary before opening replacement modules.
 * Args: package, version and directory identify the requested release.
 * Rets: 1 if a different release is mapped, 0 otherwise.
 */
int module_runtime_package_restart(const char *package, const char *version,
                                   const char *directory, module_origin origin)
{
    if (module_runtime_retired(package, version))
        return 1;
    for (size_t i = 0; i < slot_count; ++i)
        if (slots[i].package && !strcmp(slots[i].package, package) &&
            (slots[i].origin != origin || strcmp(slots[i].version, version) ||
             !route_from(&slots[i], directory)))
            return 1;
    return 0;
}

/* Purpose: Refuse same-release reuse after owned files were detached.
 * Args: borrowed exact identity. Rets: Nonzero until process exit.
 */
int module_runtime_retired(const char *name, const char *version)
{
    for (size_t i = 0; i < retired_count; ++i)
        if (!strcmp(name, retired[i].name) &&
            !strcmp(version, retired[i].version))
            return 1;
    return 0;
}

/* Purpose: Reserve hide and retirement state without changing live routes.
 * Args: empty outputs and a pinned owned release. Rets: 0 ready, -1 refused.
 */
int module_runtime_prepare_retire(module_retirement *retirement,
                                  module_package_change *change,
                                  const char *name, const char *version,
                                  const char *directory, int release)
{
    struct stat st;
    if (atomic_load(&workers) || retired_count == HANDLE_LIMIT ||
        fstat(release, &st) || !S_ISDIR(st.st_mode))
        return -1;
    for (size_t i = 0; i < slot_count; ++i) {
        command_slot *slot = &slots[i];
        if (!slot->visible || slot->origin != MODULE_ROUTE_INSTALLED ||
            slot->package == NULL || strcmp(slot->package, name) ||
            strcmp(slot->version, version) || !route_from(slot, directory))
            continue;
        if (change->count == 16)
            return -1;
        change->indices[change->count++] = i;
    }
    retirement->name = strdup(name);
    retirement->version = strdup(version);
    retirement->directory = strdup(directory);
    retirement->device = st.st_dev;
    retirement->inode = st.st_ino;
    if (retirement->name == NULL || retirement->version == NULL ||
        retirement->directory == NULL) {
        module_runtime_finish_retire(retirement, change, 0);
        return -1;
    }
    return 0;
}

/* Purpose: Commit at detach or discard a prepared owned-release removal.
 * Args: outputs own reservations. Rets: void; commit cannot allocate or fail.
 */
void module_runtime_finish_retire(module_retirement *retirement,
                                  module_package_change *change, int commit)
{
    if (commit) {
        size_t n = strlen(retirement->directory);
        for (size_t i = 0; i < mapping_count; ++i)
            if (!strncmp(mappings[i].path, retirement->directory, n) &&
                mappings[i].path[n] == '/')
                mappings[i].retired = 1;
        retired[retired_count++] = *retirement;
    } else {
        free(retirement->name);
        free(retirement->version);
        free(retirement->directory);
    }
    *retirement = (module_retirement){0};
    module_runtime_finish_package(change, commit);
}

/* Purpose: Prepare reversible hiding of a live catalog-origin package.
 * Args: change is empty; package borrows an exact package name.
 * Rets: 0 prepared, 1 no live catalog routes, -1 busy or over capacity.
 * Notes: No installed selection or catalog file is changed.
 */
int module_runtime_prepare_hide_catalog(module_package_change *change,
                                        const char *package)
{
    if (atomic_load(&workers))
        return -1;
    for (size_t i = 0; i < slot_count; ++i) {
        if (!slots[i].visible || slots[i].package == NULL ||
            slots[i].origin != MODULE_ROUTE_CATALOG ||
            strcmp(slots[i].package, package))
            continue;
        if (change->count == 16)
            return -1;
        change->indices[change->count++] = i;
    }
    return change->count ? 0 : 1;
}

/* Purpose: Prepare hiding only the matching installed package's visible set.
 * Args: change is empty; identity and installed directory are borrowed.
 * Rets: 0 prepared, 1 different release visible, -1 registry unavailable.
 */
int module_runtime_prepare_hide_exact(module_package_change *change,
                                      const char *package, const char *version,
                                      const char *directory)
{
    if (atomic_load(&workers))
        return -1;
    for (size_t i = 0; i < slot_count; ++i) {
        if (!slots[i].visible || slots[i].package == NULL ||
            strcmp(slots[i].package, package))
            continue;
        if (slots[i].origin != MODULE_ROUTE_INSTALLED ||
            strcmp(slots[i].version, version) ||
            !route_from(&slots[i], directory))
            return 1;
        if (change->count == 16)
            return -1;
        change->indices[change->count++] = i;
    }
    return 0;
}

/* Purpose: Prepare CLI remove of installed routes, even if pending differs.
 * Args: change is empty; package and root identify the installed store.
 * Rets: 0 prepared, -1 registry unavailable.
 */
int module_runtime_prepare_hide_installed(module_package_change *change,
                                          const char *package,
                                          const char *root)
{
    if (atomic_load(&workers))
        return -1;
    size_t root_length = strlen(root);
    size_t package_length = strlen(package);
    for (size_t i = 0; i < slot_count; ++i) {
        const command_slot *slot = &slots[i];
        if (!slot->visible || !slot->package ||
            slot->origin != MODULE_ROUTE_INSTALLED ||
            strcmp(slot->package, package))
            continue;
        if (strncmp(slot->path, root, root_length) ||
            slot->path[root_length] != '/')
            continue;
        const char *leaf = slot->path + root_length + 1;
        if (strncmp(leaf, package, package_length) ||
            leaf[package_length] != '-')
            continue;
        const char *version = leaf + package_length + 1;
        size_t version_length = strlen(slot->version);
        if (strncmp(version, slot->version, version_length) ||
            !route_command_suffix(slot, version + version_length))
            continue;
        if (change->count == 16)
            return -1;
        change->indices[change->count++] = i;
    }
    return 0;
}

/* Purpose: Borrow an unpublished single-command spec for package validation.
 * Args: context is reserved; path is an absolute trusted library path.
 * Rets: Process-lifetime borrowed spec, or NULL for an invalid module.
 */
static const cmd_spec_t *api_inspect_command(void *context, const char *path)
{
    (void)context;
    const aishell_module_v1 *descriptor;
    if (inspect(path, &descriptor) || descriptor->command_count != 1)
        return NULL;
    return descriptor->commands[0];
}

/* Purpose: Validate and atomically publish a package's complete command set.
 * Args: context reserved; paths/names are borrowed absolute module mappings;
 *       package/version identify immutable payload; publish selects mutation.
 * Rets: 0 valid/published, 1 restart boundary, -1 rejection with no changes.
 */
static int api_activate(void *context, const char *package, const char *version,
                        const char *const *paths, const char *const *names,
                        size_t count, int publish)
{
    (void)context;
    if (atomic_load(&workers) || package == NULL || version == NULL ||
        paths == NULL || names == NULL || count == 0 || count > 16 ||
        (!publish && slot_count + count > COMMAND_LIMIT))
        return -1;
    if (publish)
        for (size_t i = 0; i < slot_count; ++i)
            if (slots[i].package && !strcmp(slots[i].package, package) &&
                strcmp(slots[i].version, version))
                return 1;
    const cmd_spec_t *specs[16];
    for (size_t i = 0; i < count; ++i) {
        const aishell_module_v1 *module;
        if (names[i] == NULL || module_runtime_external(names[i]) ||
            inspect(paths[i], &module) != 0 || module->command_count != 1 ||
            strcmp(module->commands[0]->name, names[i]) != 0)
            return -1;
        specs[i] = module->commands[0];
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(names[i], names[j]))
                return -1;
        for (size_t j = 0; j < slot_count; ++j)
            if (slots[j].visible && !strcmp(slots[j].spec->name, names[i]) &&
                (slots[j].package == NULL || strcmp(slots[j].package, package)))
                return -1;
    }
    if (!publish)
        return 0;
    module_package_change change = {0};
    int prepared = module_runtime_prepare_exact(&change, package, version,
                                                paths, specs, count,
                                                MODULE_ROUTE_INSTALLED);
    if (prepared != 0)
        return prepared;
    module_runtime_finish_package(&change, 1);
    return 0;
}

/* Purpose: Borrow package identity for generated catalogs.
 * Args: context reserved; name selects command; outputs borrow module lifetime.
 * Rets: void; NULL identity denotes a standard module.
 */
static void api_identity(void *context, const char *name, const char **package,
                         const char **version)
{
    (void)context;
    *package = NULL;
    *version = NULL;
    for (size_t i = 0; i < slot_count; ++i)
        if (slots[i].visible && !strcmp(slots[i].spec->name, name)) {
            *package = slots[i].package;
            *version = slots[i].version;
            return;
        }
}

static aishell_host_v1 api = {sizeof(aishell_host_v1),
                                    AISHELL_ABI_V1,
                                    NULL,
                                    api_find,
                                    api_each,
                                    api_exit,
                                    api_previous,
                                    api_activate,
                                    api_hide,
                                    api_identity,
                                    api_inspect_command,
                                    api_explicit,
                                    NULL,
                                    NULL,
                                    NULL,
                                    NULL,
                                    module_runtime_retired,
                                    NULL};

/* Purpose: Register the main-thread environment service before module load.
 * Args: provider lives for the process. Rets: void.
 */
void module_runtime_set_environment(int (*provider)(const char *, const char *))
{
    api.environment_set = provider;
}

/* Purpose: Track nested legacy calls without granting prepare access.
 * Args: active selects entry or exit. Rets: void.
 */
void module_runtime_legacy(int active)
{
    atomic_fetch_add(&legacy_depth, active ? 1 : -1);
}

/* Purpose: Check the cooperative quiescent legacy dispatch boundary.
 * Args: none. Rets: Nonzero for one legacy call with no active workers.
 */
int module_runtime_environment_ready(void)
{
    return atomic_load(&legacy_depth) == 1 && !atomic_load(&workers);
}

/* Purpose: Register the local exact removal provider.
 * Args: provider is a process-lifetime callback. Rets: void.
 */
void module_runtime_set_pkg_remove(int (*provider)(const char *, const char *))
{
    api.pkg_remove = provider;
}

/* Purpose: Check whether this process still has a release's routes mapped.
 * Args: package/version are borrowed identity tokens. Rets: boolean.
 */
int module_runtime_package_mapped(const char *package, const char *version)
{
    for (size_t i = 0; i < slot_count; ++i)
        if (slots[i].package && !strcmp(slots[i].package, package) &&
            !strcmp(slots[i].version, version))
            return 1;
    return 0;
}

/* Purpose: Register the optional explicit-host selection provider.
 * Args: provider is a process-lifetime callback.
 * Rets: void.
 */
void module_runtime_set_pkg_select(int (*provider)(const char *, const char *))
{
    api.pkg_select = provider;
}

/* Purpose: Set the optional CLI install route transaction adapter.
 * Args: provider is borrowed for process life. Rets: void.
 */
void module_runtime_set_pkg_install(const aishell_pkg_install_routes *provider)
{
    api.pkg_install_routes = provider;
}

/* Purpose: Set the explicit host provider before binding any module.
 * Args: provider is a process-lifetime callback.
 * Rets: void.
 */
void module_runtime_set_pkg_list(pkg_list_provider provider)
{
    api.pkg_list = provider;
}

/* Purpose: Expose the immutable host table without exporting ELF globals.
 * Args: none.
 * Rets: Process-lifetime borrowed API table.
 */
const aishell_host_v1 *module_runtime_api(void) { return &api; }

/* Purpose: Refresh optional discovery between sequential dispatches.
 * Args: none.
 * Rets: void; refreshers diagnose their own recoverable failures.
 */
void module_runtime_refresh(void)
{
    if (explicit_selection || atomic_load(&workers))
        return;
    for (size_t i = 0; i < refresh_count; ++i)
        refreshers[i]();
}

/* Purpose: Set loop state before calling a process-state command.
 * Args: previous is the last result.
 * Rets: void.
 */
void module_runtime_status(int previous)
{
    if (atomic_load(&workers))
        return;
    previous_status = previous;
    stopped = 0;
}

/* Purpose: Observe an exit request after callback return.
 * Args: none.
 * Rets: Nonzero for orderly stop.
 */
int module_runtime_stopped(void) { return stopped; }

/* Purpose: Discover standard modules beside the real executable, not cwd/PATH.
 * Args: none.
 * Rets: 0 initialized, -1 executable-path discovery failure.
 */
int module_runtime_start(void)
{
    if (initialized)
        return 0;
    initialized = 1;
    char path[4096];
    ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (n < 0 || (size_t)n >= sizeof(path) - 1)
        return -1;
    path[n] = '\0';
    char *slash = strrchr(path, '/');
    if (slash == NULL)
        return -1;
    *slash = '\0';
    char directory[4096];
    int length = snprintf(directory, sizeof(directory), "%s/modules", path);
    if (length < 0 || (size_t)length >= sizeof(directory))
        return -1;
    struct dirent **entries = NULL;
    int count = scandir(directory, &entries, NULL, alphasort);
    for (int i = 0; i < count; ++i) {
        const char *name = entries[i]->d_name;
        size_t size = strlen(name);
        if (size > 3 && !strcmp(name + size - 3, ".so")) {
            length = snprintf(path, sizeof(path), "%s/%s", directory, name);
            const aishell_module_v1 *d = NULL;
            if (length > 0 && (size_t)length < sizeof(path) &&
                inspect(path, &d) == 0) {
                int conflict = slot_count + d->command_count > COMMAND_LIMIT;
                for (size_t j = 0; j < d->command_count; ++j)
                    if (find_command(d->commands[j]->name))
                        conflict = 1;
                if (conflict)
                    fprintf(stderr, "aishell: duplicate module: %s\n", name);
                else {
                    for (size_t j = 0; j < d->command_count; ++j)
                        register_command(d->commands[j]);
                    if (d->refresh != NULL)
                        refreshers[refresh_count++] = d->refresh;
                }
            }
        }
        free(entries[i]);
    }
    free(entries);
    if (find_command("pkg") == NULL)
        fputs("aishell: pkg.so unavailable; restore the complete release's "
              "modules directory for package recovery\n",
              stderr);
    module_runtime_refresh();
    return 0;
}

/* Purpose: Borrow an opt-in worker for an already inspected spec.
 * Args: spec is process-lifetime module storage. Rets: worker or NULL.
 */
const aishell_worker_v1 *module_runtime_worker(const cmd_spec_t *spec)
{
    for (size_t i = 0; i < handle_count; ++i) {
        const aishell_module_v1 *d = observed[i];
        const aishell_execution_v1 *e = executions[i];
        if (d == NULL || e == NULL)
            continue;
        for (size_t j = 0; j < d->command_count; ++j)
            if (d->commands[j] == spec)
                for (size_t k = 0; k < e->count; ++k)
                    if (!strcmp(e->commands[k].name, spec->name))
                        return &e->commands[k];
    }
    return NULL;
}

/* Purpose: Borrow a compatible provider from the visible ls module only.
 * Args: none.
 * Rets: A borrowed process-lifetime provider or NULL.
 * Notes: No load or publication. Match the exact registered command pointer.
 */
const aishell_list_files_v1 *module_runtime_list_files(void)
{
    const cmd_spec_t *spec = find_command("ls");
    if (spec == NULL)
        return NULL;
    for (size_t i = 0; i < handle_count; ++i) {
        const aishell_module_v1 *d = observed[i];
        if (d == NULL)
            continue;
        for (size_t j = 0; j < d->command_count; ++j) {
            if (d->commands[j] != spec)
                continue;
            void *symbol = dlsym(handles[i], AISHELL_LIST_FILES_ENTRY);
            aishell_list_files_entry_fn entry = NULL;
            if (symbol == NULL || sizeof(entry) != sizeof(symbol))
                return NULL;
            memcpy(&entry, &symbol, sizeof(entry));
            const aishell_list_files_v1 *p = entry();
            if (p != NULL && p->size >= sizeof(*p) &&
                p->version == AISHELL_LIST_FILES_V1 && p->command == spec &&
                p->collect != NULL && p->release != NULL && p->row != NULL)
                return p;
            return NULL;
        }
    }
    return NULL;
}

/* Purpose: Borrow a typed provider for an exact visible command.
 * Args: name is borrowed. Rets: Valid module-owned provider or NULL.
 * Notes: Do not load modules. Match the exact registered command pointer.
 */
const aishell_text_tool_v1 *module_runtime_text_tool(const char *name)
{
    const cmd_spec_t *spec = find_command(name);
    if (!spec || !spec->visit_metadata)
        return NULL;
    for (size_t i = 0; i < handle_count; ++i) {
        const aishell_module_v1 *d = observed[i];
        if (!d)
            continue;
        for (size_t j = 0; j < d->command_count; ++j) {
            if (d->commands[j] != spec)
                continue;
            void *symbol = dlsym(handles[i], AISHELL_TEXT_TOOL_ENTRY);
            aishell_text_tool_entry_fn entry = NULL;
            if (!symbol || sizeof(entry) != sizeof(symbol))
                return NULL;
            memcpy(&entry, &symbol, sizeof(entry));
            const aishell_text_tool_v1 *p = entry();
            if (p && p->size >= sizeof(*p) &&
                p->version == AISHELL_TEXT_TOOL_V1 && p->command == spec &&
                p->describe && p->render)
                return p;
            return NULL;
        }
    }
    return NULL;
}

/* Purpose: Resolve one typed provider from its exact visible command.
 * Args: name is borrowed. Rets: process-lifetime provider or NULL.
 */
const aishell_fs_tool_v1 *module_runtime_fs_tool(const char *name)
{
    const cmd_spec_t *spec = find_command(name);
    if (!spec)
        return NULL;
    for (size_t i = 0; i < handle_count; ++i) {
        const aishell_module_v1 *d = observed[i];
        if (!d)
            continue;
        for (size_t j = 0; j < d->command_count; ++j) {
            if (d->commands[j] != spec)
                continue;
            void *symbol = dlsym(handles[i], AISHELL_FS_TOOL_ENTRY);
            aishell_fs_tool_entry_fn entry = NULL;
            if (!symbol || sizeof(entry) != sizeof(symbol))
                return NULL;
            memcpy(&entry, &symbol, sizeof(entry));
            const aishell_fs_tool_v1 *p = entry();
            if (p && p->size >= sizeof(*p) &&
                p->version == AISHELL_FS_TOOL_V1 && p->command == spec &&
                p->description &&
                p->kind >= AISHELL_FS_IDENTITY && p->kind <= AISHELL_FS_MOVE &&
                (p->kind < AISHELL_FS_CREATE ? p->run != NULL :
                                             p->write != NULL))
                return p;
            return NULL;
        }
    }
    return NULL;
}

/* Purpose: Freeze host mutation through worker joins.
 * Args: active selects the invocation lifecycle. Rets: void.
 */
void module_runtime_workers(int active) { atomic_store(&workers, active); }

/* Purpose: Retain the old initializer spelling for parser-test callers.
 * Args: none.
 * Rets: Dynamic discovery status; no static command fallback.
 */
int register_all_builtin_commands(void) { return module_runtime_start(); }
