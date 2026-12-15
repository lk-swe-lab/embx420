#include "pkg_list.h"      /* Operation and document API. */
#include "pkg_inventory.h" /* Shared native inventory walker. */

#define PKG_LIST_VERB "list"
#define PKG_LIST_CLI "pkg " PKG_LIST_VERB
#define PKG_LIST_NAME "pkg_" PKG_LIST_VERB
#define PKG_LIST_SUMMARY "List retained releases and their persisted selection."
#define PKG_RETAINED_TEXT "retained"
#define PKG_ACTIVE_TEXT "active"
#define PKG_LIST_RESULT                                                        \
    "{\"type\":\"object\",\"additionalProperties\":false,\"required\":["       \
    "\"rows\"],"                                                               \
    "\"properties\":{\"rows\":{\"type\":\"array\",\"items\":{\"type\":"        \
    "\"object\","                                                              \
    "\"additionalProperties\":false,\"required\":[\"name\",\"version\","       \
    "\"selection\"],"                                                          \
    "\"properties\":{\"name\":{\"type\":\"string\"},\"version\":{\"type\":"    \
    "\"string\"},"                                                             \
    "\"selection\":{\"enum\":[\"" PKG_RETAINED_TEXT "\",\"" PKG_ACTIVE_TEXT    \
    "\"]}}}}}}"
#define PKG_LIST_INPUT                                                         \
    "{\"type\":\"object\",\"properties\":{},"                                  \
    "\"additionalProperties\":false}"

const char pkg_list_verb[] = PKG_LIST_VERB;
const char pkg_list_usage[] = PKG_LIST_CLI;

/* Purpose: Normalize a request with no operands or input fields.
 * Args: fields is the input count; request receives the normalized value.
 * Rets: Success or invalid input.
 */
int pkg_list_normalize(size_t fields, pkg_list_request *request)
{
    if (fields != 0)
        return PKG_LIST_INVALID;
    *request = PKG_LIST_EMPTY;
    return PKG_LIST_OK;
}

/* Purpose: Return the display label for a persisted selection.
 * Args: selection is the row value.
 * Rets: Borrowed static label.
 */
const char *pkg_selection_text(pkg_selection selection)
{
    return selection == PKG_ACTIVE ? PKG_ACTIVE_TEXT : PKG_RETAINED_TEXT;
}

typedef struct {
    pkg_list_sink sink;
    void *context;
} list_output;

/* Purpose: Pass only the list projection to the caller's row sink.
 * Args: row and record are borrowed; context points to a list_output.
 * Rets: Sink status.
 */
static int emit_row(const pkg_list_row *row, const pkg_record *record,
                    void *context)
{
    (void)record;
    list_output *out = context;
    return out->sink(row, out->context);
}

/* Purpose: Pass inventory rows to an invocation-local sink.
 * Args: request is normalized; sink borrows context and rows; errors is
 *       optional; budget is NULL for legacy calls.
 * Rets: Success, store/sink failure, invalid input or limit exceeded.
 */
static int run_list(pkg_list_request request, pkg_list_sink sink,
                    void *context, FILE *errors, pkg_scan_budget *budget)
{
    if (request != PKG_LIST_EMPTY || sink == NULL)
        return PKG_LIST_INVALID;
    list_output output = {sink, context};
    int status = pkg_inventory_walk_budget(NULL, emit_row, &output, errors,
                                           budget);
    if (budget && budget->limited)
        return PKG_LIST_LIMIT;
    return status != 0 ? PKG_LIST_FAILED : PKG_LIST_OK;
}

/* Purpose: Run the module ABI provider without call-wide limits.
 * Args: provider is unused; request is normalized; sink borrows context/rows;
 *       errors is optional.
 * Rets: Success, store/sink failure or invalid input.
 */
int pkg_list_run(void *provider, pkg_list_request request, pkg_list_sink sink,
                 void *context, FILE *errors)
{
    (void)provider;
    return run_list(request, sink, context, errors, NULL);
}

/* Purpose: Run the native operation with the laptop call-wide limits.
 * Args: request is normalized; sink borrows context and rows.
 * Rets: Success, store/sink failure, invalid input or limit exceeded.
 */
int pkg_list_run_bounded(pkg_list_request request, pkg_list_sink sink,
                         void *context)
{
    pkg_scan_budget budget = {.rows = 64,
                              .root_entries = 256,
                              .nested_entries = 4096,
                              .bytes = 8u * 1024u * 1024u,
                              .read_retries = 8};
    return run_list(request, sink, context, NULL, &budget);
}

/* Purpose: Write operation help or its closed input schema.
 * Args: out is a borrowed stream; format selects the document.
 * Rets: 0 success, -1 invalid format or stream error.
 */
int pkg_list_write_doc(FILE *out, pkg_list_format format)
{
    int status;
    switch (format) {
    case PKG_LIST_MD:
        status = fputs("# `" PKG_LIST_CLI "`\n\n" PKG_LIST_SUMMARY "\n", out);
        break;
    case PKG_LIST_JSON:
        status = fputs("{\"name\":\"" PKG_LIST_NAME
                       "\",\"description\":\"" PKG_LIST_SUMMARY
                       "\",\"usage\":\"" PKG_LIST_CLI
                       "\",\"inputSchema\":" PKG_LIST_INPUT
                       ",\"outputSchema\":" PKG_LIST_RESULT "}\n",
                       out);
        break;
    case PKG_LIST_SCHEMA:
        status = fputs(PKG_LIST_INPUT "\n", out);
        break;
    default:
        return -1;
    }
    return status < 0 || ferror(out) ? -1 : 0;
}
