/* Summary: Define the local MCP socket controls.
 * Purpose: Let AiShell start, service, and stop the MCP socket.
 */

#ifndef HOST_MCP_TRANSPORT_H
#define HOST_MCP_TRANSPORT_H
#include "host_mcp.h" /* host_mcp_reply. */

int host_mcp_local_catalog(host_mcp_reply *reply);
int host_mcp_local_proposal(const char *proposal,
                            int (*confirm)(const char *, const char *),
                            host_mcp_reply *reply);

int host_mcp_control(int argc, char **argv);
void host_mcp_start_default(void);
int host_mcp_stop(void);
int host_mcp_wait(void);
void host_mcp_input_tick(int (*tick)(void));

#endif