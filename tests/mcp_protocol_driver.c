#include "host_mcp.h" /* Frame handler and owned reply. */
#include "pkg_fs.h"   /* pkg_root and read-only store entry point. */
#include "pkg_list.h" /* pkg_list_write_doc, PKG_LIST_JSON. */
#include <stdint.h>   /* uint32_t. */
#include <stdio.h>    /* fread, fwrite, ferror, putchar, stdout, stdin. */
#include <stdlib.h>   /* abort, free, getenv. */
#include <string.h>   /* strcmp. */

int __real_pkg_root_open_existing(pkg_root *root);
int __real_pkg_list_run_bounded(pkg_list_request request, pkg_list_sink sink,
                                void *context);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);

/* Purpose: Fail one reply allocation when requested by the fixture.
 * Args: size is the allocation size.
 * Rets: Real allocation or NULL for the injected failure.
 */
void *__wrap_malloc(size_t size)
{
    static int failed;
    if (!failed && size == HOST_MCP_REPLY_MAX + 1 &&
        getenv("MCP_TEST_FAIL_REPLY")) {
        failed = 1;
        return NULL;
    }
    return __real_malloc(size);
}

/* Purpose: Fail the first parser node allocation when requested.
 * Args: count and size specify the allocation.
 * Rets: Real allocation or NULL for the injected failure.
 */
void *__wrap_calloc(size_t count, size_t size)
{
    static int failed;
    if (!failed && getenv("MCP_TEST_FAIL_PARSE")) {
        failed = 1;
        return NULL;
    }
    return __real_calloc(count, size);
}

/* Purpose: Supply a synthetic row for encoding-only boundary tests.
 * Args: request is the normalized operation; sink borrows row and context.
 * Rets: Real operation status or status from the synthetic row.
 */
int __wrap_pkg_list_run_bounded(pkg_list_request request, pkg_list_sink sink,
                                void *context)
{
    const char *text = getenv("MCP_TEST_ROW");
    if (text) {
        pkg_list_row row = {"fixture", text, PKG_RETAINED};
        return sink(&row, context) == 0 ? PKG_LIST_OK : PKG_LIST_FAILED;
    }
    return __real_pkg_list_run_bounded(request, sink, context);
}

/* Purpose: Fail the fixture if rejected input reaches the store.
 * Args: root receives the real store when access is allowed.
 * Rets: The real open status.
 */
int __wrap_pkg_root_open_existing(pkg_root *root)
{
    if (getenv("MCP_TEST_NO_STORE"))
        abort();
    return __real_pkg_root_open_existing(root);
}

/* Purpose: Pass length-prefixed test frames to one session in process.
 * Args: argc and argv select frame processing or descriptor export.
 * Rets: 0 success, 1 fixture I/O or handler contract failure.
 */
int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--descriptor") == 0)
        return pkg_list_write_doc(stdout, PKG_LIST_JSON) != 0;
    if (argc != 1)
        return 1;
    host_mcp_session session = {0};
    char frame[8192];
    uint32_t size;
    while (fread(&size, sizeof(size), 1, stdin) == 1) {
        if (size > sizeof(frame) || fread(frame, 1, size, stdin) != size)
            return 1;
        host_mcp_reply reply = {0};
        host_mcp_status status =
            host_mcp_handle(&session, -1, frame, size, &reply);
        int failed = 0;
        if (status == HOST_MCP_REPLY) {
            failed = reply.data == NULL || reply.size == 0 ||
                     reply.size > HOST_MCP_REPLY_MAX ||
                     reply.data[reply.size - 1] != '\n' ||
                     fwrite(reply.data, 1, reply.size, stdout) != reply.size;
        } else {
            failed = reply.data != NULL || reply.size != 0;
            if (!failed)
                failed = putchar(status == HOST_MCP_SILENT ? '\n' :
                                 status == HOST_MCP_OVERSIZE ? 'L' : 'E') < 0 ||
                         (status != HOST_MCP_SILENT && putchar('\n') < 0);
        }
        free(reply.data);
        if (failed)
            return 1;
    }
    return ferror(stdin) || ferror(stdout);
}
