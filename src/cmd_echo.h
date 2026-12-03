/* Summary: Declare the echo command and worker descriptors.
 * Purpose: Share one command between Week 3 and the native catalog.
 */
#ifndef CMD_ECHO_H
#define CMD_ECHO_H

#include "cmd_spec.h"      /* cmd_spec_t. */
#include "execution_abi.h" /* aishell_worker_v1. */

extern const cmd_spec_t cmd_echo_spec;
extern const aishell_worker_v1 cmd_echo_worker;

#endif
