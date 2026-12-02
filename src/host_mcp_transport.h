#ifndef HOST_MCP_TRANSPORT_H
#define HOST_MCP_TRANSPORT_H

int host_mcp_control(int argc, char **argv);
int host_mcp_stop(void);
int host_mcp_wait(void);

#endif