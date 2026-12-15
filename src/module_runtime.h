#ifndef MODULE_RUNTIME_H
#define MODULE_RUNTIME_H
#include <sys/types.h> /* dev_t, ino_t. */
#include "module_abi.h" /* aishell_host_v1. */
void module_runtime_set_environment(int (*provider)(const char *, const char *));
void module_runtime_legacy(int active);
int module_runtime_environment_ready(void);
#include "execution_abi.h" /* Optional worker descriptors. */
#include "cmd_ls.h"        /* Optional ls provider descriptor. */
#include "fs_tool_abi.h" /* Optional typed filesystem provider. */
const aishell_fs_tool_v1 *module_runtime_fs_tool(const char *name);
#include "mcp_text_abi.h"  /* Optional text tool descriptor. */
const aishell_worker_v1 *module_runtime_worker(const cmd_spec_t *spec);
const aishell_list_files_v1 *module_runtime_list_files(void);
const aishell_text_tool_v1 *module_runtime_text_tool(const char *name);
void module_runtime_workers(int active);
int module_runtime_external_add(const char *mapping);
const char *module_runtime_external(const char *name);
int module_runtime_start(void);
/* Explicit mode forbids automatic module/store discovery. */
void module_runtime_set_explicit(int enabled);
int module_runtime_is_explicit(void);
void module_runtime_set_pkg_list(pkg_list_provider provider);
void module_runtime_set_pkg_select(int (*provider)(const char *, const char *));
void module_runtime_set_pkg_remove(int (*provider)(const char *, const char *));
int module_runtime_package_mapped(const char *package, const char *version);
/* Internal retained loader-path inventory. Read only at a quiescent boundary.
 * Paths are borrowed for process life, including rejected inspections.
 * This records input spelling, not package ownership or physical identity.
 * At most 2048 distinct successful dlopen path spellings are retained.
 * A missing path or failed dlopen creates no record. */
size_t module_runtime_observation_count(void);
const char *module_runtime_observation_path(size_t index, int *valid);
int module_runtime_path_mapped(const char *path);
void module_runtime_set_pkg_install(const aishell_pkg_install_routes *provider);
void module_runtime_refresh(void);
void module_runtime_status(int previous);
int module_runtime_stopped(void);
const aishell_host_v1 *module_runtime_api(void);
/* Internal package transaction. Prepare at the quiescent host boundary.
 * Finish exactly once, publishing or discarding it without failure. */
typedef enum { MODULE_ROUTE_INSTALLED, MODULE_ROUTE_CATALOG } module_origin;
typedef struct {
    module_origin origin;
    size_t count;
    size_t indices[16];
    const cmd_spec_t *specs[16];
    char *paths[16];
    char *owner;
    char *version;
    int visible;
} module_package_change;

const cmd_spec_t *module_runtime_inspect_quiet(void *context, const char *path);
int module_runtime_prepare_exact(module_package_change *change,
                                 const char *package, const char *version,
                                 const char *const *paths,
                                 const cmd_spec_t *const *specs, size_t count,
                                 module_origin origin);
int module_runtime_prepare_hide_catalog(module_package_change *change,
                                        const char *package);
int module_runtime_prepare_hide_exact(module_package_change *change,
                                      const char *package, const char *version,
                                      const char *directory);
int module_runtime_package_restart(const char *package, const char *version,
                                   const char *directory, module_origin origin);
int module_runtime_prepare_hide_installed(module_package_change *change,
                                          const char *package,
                                          const char *root);
/* An owned release retirement is reserved before filesystem detach.
 * Native mappings and borrowed descriptors remain valid until process exit. */
typedef struct {
    char *name;
    char *version;
    char *directory;
    dev_t device;
    ino_t inode;
} module_retirement;
int module_runtime_prepare_retire(module_retirement *retirement,
                                  module_package_change *change,
                                  const char *name, const char *version,
                                  const char *directory, int release);
void module_runtime_finish_retire(module_retirement *retirement,
                                  module_package_change *change, int commit);
int module_runtime_retired(const char *name, const char *version);
void module_runtime_finish_package(module_package_change *change, int commit);
#endif
