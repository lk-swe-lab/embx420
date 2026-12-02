#ifndef HOST_MCP_H
#define HOST_MCP_H
#include <stddef.h> /* size_t. */

#define HOST_MCP_FRAME_MAX 4096u
#define HOST_MCP_REPLY_MAX (24u * 1024u)

typedef struct {
    enum { MCP_NEW, MCP_INITIALIZING, MCP_READY } phase;
} host_mcp_session;

typedef struct {
    char *data;
    size_t size;
} host_mcp_reply;

typedef enum {
    HOST_MCP_SILENT, HOST_MCP_REPLY, HOST_MCP_OVERSIZE, HOST_MCP_FAILED
} host_mcp_status;

/* Zero-init one session per admitted peer. Workspace is a borrowed pinned
 * descriptor or -1. Pass a complete payload without LF and an empty reply.
 * Only HOST_MCP_REPLY transfers data (free it);
 * size counts the final LF. OVERSIZE and FAILED have no bytes to send.
 * Calls are sequential. This function does not admit peers or do frame I/O. */
host_mcp_status host_mcp_handle(host_mcp_session *session, int workspace,
                                const char *frame, size_t size,
                                host_mcp_reply *reply);
#endif
