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
void module_runtime_refresh(void);
void module_runtime_status(int previous);
int module_runtime_stopped(void);
const aishell_host_v1 *module_runtime_api(void);
#endif
