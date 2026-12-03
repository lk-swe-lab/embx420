#ifndef MODULE_RUNTIME_H
#define MODULE_RUNTIME_H
#include "module_abi.h"    /* aishell_host_v1. */
#include "execution_abi.h" /* Optional worker descriptors. */
#include "cmd_ls.h"        /* Optional ls provider descriptor. */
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
int module_runtime_prepare_hide_exact(module_package_change *change,
                                      const char *package, const char *version,
                                      const char *directory);
int module_runtime_package_restart(const char *package, const char *version,
                                   const char *directory, module_origin origin);
int module_runtime_prepare_hide_installed(module_package_change *change,
                                          const char *package,
                                          const char *root);
void module_runtime_finish_package(module_package_change *change, int commit);
#endif
