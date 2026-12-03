/* Summary: Register the package list provider and collect result rows.
 * Purpose: Let the CLI and MCP use the same read-only package inventory.
 */

#define _POSIX_C_SOURCE 200809L
#include "host_pkg_list.h"  /* Typed result and decoded input. */
#include "module_runtime.h" /* Host provider registration. */
#include "pkg_inventory.h"  /* Internal bounded list operation. */
#include <stdint.h>         /* SIZE_MAX. */
#include <stdlib.h>         /* realloc, free. */
#include <string.h>         /* strdup. */

/* Purpose: Register the native inventory provider in the explicit host.
 * Args: none.
 * Rets: void.
 */
void host_pkg_list_enable(void) { module_runtime_set_pkg_list(pkg_list_run); }

/* Purpose: Release copied result rows and reset their owner.
 * Args: result borrows a result from host_pkg_list_collect.
 * Rets: void.
 */
void pkg_list_result_free(pkg_list_result *result)
{
    for (size_t i = 0; i < result->count; ++i) {
        free((void *)result->rows[i].name);
        free((void *)result->rows[i].version);
    }
    free(result->rows);
    *result = (pkg_list_result){0};
}

typedef struct {
    pkg_list_result result;
    size_t capacity;
} row_buffer;

/* Purpose: Copy a borrowed row without rendering or writing it.
 * Args: row is borrowed; context points to the invocation's row_buffer.
 * Rets: 0 success, -1 allocation failure.
 */
static int collect_row(const pkg_list_row *row, void *context)
{
    row_buffer *buffer = context;
    if (buffer->result.count == buffer->capacity) {
        if (buffer->capacity > SIZE_MAX / sizeof(*row) / 2)
            return -1;
        size_t capacity = buffer->capacity ? buffer->capacity * 2 : 8;
        pkg_list_row *rows =
            realloc(buffer->result.rows, capacity * sizeof(*row));
        if (rows == NULL)
            return -1;
        buffer->result.rows = rows;
        buffer->capacity = capacity;
    }
    char *name = strdup(row->name), *version = strdup(row->version);
    if (name == NULL || version == NULL) {
        free(name);
        free(version);
        return -1;
    }
    buffer->result.rows[buffer->result.count++] =
        (pkg_list_row){name, version, row->selection};
    return 0;
}

/* Purpose: Validate decoded input and collect rows before returning them.
 * Args: input is NULL or a borrowed tree; out is an empty result;
 *       bounded selects the native operation with call-wide limits.
 * Rets: Operation status. No partial result escapes on failure.
 */
static int collect(const pj_value *input, pkg_list_result *out, int bounded)
{
    pkg_list_request request;
    if ((input && input->type != PJ_OBJECT) ||
        pkg_list_normalize(input && input->child, &request))
        return PKG_LIST_INVALID;
    row_buffer buffer = {0};
    int status;
    if (bounded) {
        status = pkg_list_run_bounded(request, collect_row, &buffer);
    } else {
        const aishell_host_v1 *host = module_runtime_api();
        if (host->pkg_list == NULL)
            return PKG_LIST_FAILED;
        status = host->pkg_list(host->context, request, collect_row, &buffer,
                                NULL);
    }
    if (status != PKG_LIST_OK)
        pkg_list_result_free(&buffer.result);
    else
        *out = buffer.result;
    return status;
}

/* Purpose: Collect rows through the legacy (uncapped) host provider.
 * Args: input is NULL or a borrowed tree; out is an empty result.
 * Rets: Operation status; out owns rows only on success.
 */
int host_pkg_list_collect(const pj_value *input, pkg_list_result *out)
{
    return collect(input, out, 0);
}

/* Purpose: Collect native inventory without changing the store.
 * Args: input is NULL or a borrowed tree; out is an empty result.
 * Rets: Operation status (including PKG_LIST_LIMIT); no partial result.
 */
int host_pkg_list_collect_bounded(const pj_value *input, pkg_list_result *out)
{
    return collect(input, out, 1);
}
