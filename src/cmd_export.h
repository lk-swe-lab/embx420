/* Summary: Declare the export package command.
 * Purpose: Keep export outside the host command inventory.
 */
#ifndef AISHELL_CMD_EXPORT_H
#define AISHELL_CMD_EXPORT_H
#include "module_abi.h" /* cmd_spec_t, aishell_host_v1. */
extern const cmd_spec_t cmd_export_spec;
void export_bind(const aishell_host_v1 *host);
#endif
