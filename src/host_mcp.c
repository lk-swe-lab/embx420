/* Summary: Handle MCP requests and build replies.
 * Purpose: Let clients find and call the tools that AiShell exposes.
 */

#define _POSIX_C_SOURCE 200809L
#include "host_mcp.h"      /* Session, frame and reply limits. */
#include "host_pkg_list.h" /* Bounded inventory and row ownership. */
#include "host_pkg_selection.h" /* Exact activation and deactivation. */
#include "module_runtime.h" /* Visible ls and text tool providers. */
#include "pkg_fs.h"        /* pkg_child_dir. */
#include "pkg_json.h"      /* pj_parse, pj_free, pj_get, pj_value. */
#include "pkg_list.h"      /* pkg_list_write_doc, pkg_selection_text. */
#include <dirent.h>        /* DIR, fdopendir, closedir. */
#include <errno.h>         /* errno, ENOMEM, E2BIG. */
#include <inttypes.h>      /* PRIdMAX. */
#include <stdio.h>         /* FILE, fmemopen, fclose, snprintf. */
#include <stdlib.h>        /* malloc, free. */
#include <string.h>        /* memchr, memcpy, strcmp, strlen, strspn,
                             strcspn, strdup, strtok_r. */
#include <unistd.h>        /* close. */

#define MCP_VERSION "2025-11-25"
#define KEYS(...) (const char *const[]){__VA_ARGS__, NULL}
#define LIST_FILES "list_files"
#define HELLO_TOOL "hello"
#define PATH_KEY "path"
#define LIST_FILES_EXAMINED 256u

static const char files_descriptor[] =
    "{\"name\":\"" LIST_FILES "\","
    "\"description\":\"List visible entries in a workspace directory.\","
    "\"inputSchema\":{\"type\":\"object\",\"additionalProperties\":false,"
    "\"properties\":{\"" PATH_KEY "\":{\"type\":\"string\",\"minLength\":1,"
        "\"default\":\".\",\"description\":\"Relative directory path. "
        "No parent steps or symbolic links.\"}}},"
    "\"annotations\":{\"readOnlyHint\":true}}";

static const struct {
    const char *name;
    const char *description;
    pkg_selection_status (*run)(pkg_selection_request);
} package_tools[] = {
    {"pkg_activate", "Activate an exact installed package version.",
     host_pkg_activate_exact},
    {"pkg_deactivate", "Deactivate an exact selected package version.",
     host_pkg_deactivate_exact},
};

#define PACKAGE_TOOL_COUNT (sizeof(package_tools) / sizeof(package_tools[0]))
#define PACKAGE_NAME "name"
#define PACKAGE_VERSION "version"

typedef struct {
    char *data;
    size_t size;
    int full;
    int local;
    int tool_failed;
} writer;

/* Purpose: Append bytes or mark the whole reply too large.
 * Args: out is bounded; data and size specify non-overlapping source bytes.
 * Rets: void.
 */
static void append(writer *out, const char *data, size_t size)
{
    if (out->full || size > HOST_MCP_REPLY_MAX - out->size) {
        out->full = 1;
        return;
    }
    memcpy(out->data + out->size, data, size);
    out->size += size;
}

/* Purpose: Append a NUL-terminated JSON fragment.
 * Args: out is bounded; text is the fragment.
 * Rets: void.
 */
static void put(writer *out, const char *text)
{
    append(out, text, strlen(text));
}

/* Purpose: Write one JSON string from validated UTF-8.
 * Args: out is bounded; text and size specify the unquoted bytes.
 * Rets: void.
 */
static void quote(writer *out, const char *text, size_t size)
{
    static const char hex[] = "0123456789abcdef";
    put(out, "\"");
    for (size_t i = 0; !out->full && i < size; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c == '"' || c == '\\') {
            char escaped[] = {'\\', (char)c};
            append(out, escaped, sizeof(escaped));
        } else if (c < 32) {
            char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            append(out, escaped, sizeof(escaped));
        } else {
            append(out, text + i, 1);
        }
    }
    put(out, "\"");
}

/* Purpose: Check the supported ID policy without numeric conversion.
 * Args: id is a decoded JSON value or NULL.
 * Rets: 1 for a string or lexical integer, 0 otherwise.
 */
static int valid_id(const pj_value *id)
{
    return id && (id->type == PJ_STRING ||
                  (id->type == PJ_NUMBER &&
                   id->text[strspn(id->text, "-0123456789")] == '\0'));
}

/* Purpose: Start a JSON-RPC reply, without an ID if none is usable.
 * Args: out is reset; id is validated or NULL.
 * Rets: void.
 */
static void begin(writer *out, const pj_value *id)
{
    out->size = 0;
    out->full = 0;
    if (out->local) {
        put(out, "{");
        return;
    }
    put(out, "{\"jsonrpc\":\"2.0\",");
    if (id) {
        put(out, "\"id\":");
        if (id->type == PJ_STRING)
            quote(out, id->text, strlen(id->text));
        else
            put(out, id->text);
        put(out, ",");
    }
}

/* Purpose: Replace any tentative reply with a fixed JSON-RPC error.
 * Args: out is bounded; id is validated or NULL; field is constant JSON.
 * Rets: void.
 * Notes: Emit a null ID when no request ID is usable.
 */
static void rpc_error(writer *out, const pj_value *id, const char *field)
{
    begin(out, id);
    if (!id)
        put(out, "\"id\":null,");
    put(out, "\"error\":{\"code\":");
    put(out, field);
    put(out, "}");
}

#define PARSE_ERROR "-32700,\"message\":\"Parse error\""
#define INVALID_REQUEST "-32600,\"message\":\"Invalid request\""
#define NOT_FOUND "-32601,\"message\":\"Method not found\""
#define INVALID_PARAMS "-32602,\"message\":\"Invalid params\""
#define INTERNAL_ERROR "-32603,\"message\":\"Internal error\""
#define NOT_READY "-32002,\"message\":\"Session not ready\""

/* Purpose: Check a value's decoded type.
 * Args: value is borrowed or NULL; expected is the required type.
 * Rets: 1 if present and matching, 0 otherwise.
 */
static int is(const pj_value *value, pj_type expected)
{
    return value && value->type == expected;
}

/* Purpose: Check for a particular JSON string value.
 * Args: value is borrowed or NULL; text is the required decoded string.
 * Rets: 1 if matching, 0 otherwise.
 */
static int equals(const pj_value *value, const char *text)
{
    return is(value, PJ_STRING) && strcmp(value->text, text) == 0;
}

/* Purpose: Reject fields outside the supported subset.
 * Args: object is an object or NULL; keys is a NULL-terminated allowlist.
 * Rets: 1 if every field is allowed, 0 otherwise.
 */
static int only(const pj_value *object, const char *const *keys)
{
    for (const pj_value *field = object ? object->child : NULL; field;
         field = field->next) {
        const char *const *key = keys;
        while (*key && strcmp(*key, field->key))
            ++key;
        if (!*key)
            return 0;
    }
    return 1;
}

/* Purpose: Check common optional params metadata without acting on it.
 * Args: params is a borrowed object or NULL.
 * Rets: 1 if omitted or valid, 0 otherwise.
 */
static int meta_valid(const pj_value *params)
{
    const pj_value *meta = pj_get(params, "_meta");
    const pj_value *token = pj_get(meta, "progressToken");
    return !meta || (is(meta, PJ_OBJECT) && (!token || valid_id(token)));
}

/* Purpose: Validate the fields needed for lifecycle negotiation.
 * Args: params is a borrowed object or NULL.
 * Rets: 1 valid, 0 invalid.
 * Notes: Client capabilities and extra client info do not grant access.
 */
static int init_valid(const pj_value *params)
{
    const pj_value *info = pj_get(params, "clientInfo");
    return only(params, KEYS("protocolVersion", "capabilities", "clientInfo",
                             "_meta")) && meta_valid(params) &&
           is(pj_get(params, "protocolVersion"), PJ_STRING) &&
           is(pj_get(params, "capabilities"), PJ_OBJECT) &&
           is(info, PJ_OBJECT) && is(pj_get(info, "name"), PJ_STRING) &&
           is(pj_get(info, "version"), PJ_STRING);
}

/* Purpose: Format an initialize result or reject incorrect negotiation.
 * Args: out is bounded; session, id and params are borrowed.
 * Rets: 1 to advance to initializing after a complete reply, 0 otherwise.
 */
static int initialize(writer *out, const host_mcp_session *session,
                      const pj_value *id, const pj_value *params)
{
    if (session->phase != MCP_NEW) {
        rpc_error(out, id, INVALID_REQUEST);
    } else if (!init_valid(params)) {
        rpc_error(out, id, INVALID_PARAMS);
    } else {
        put(out, "\"result\":{\"protocolVersion\":\"" MCP_VERSION
                 "\",\"capabilities\":{\"tools\":{}},"
                 "\"serverInfo\":{\"name\":\"AiShell\",\"version\":\"1\"}}");
        return 1;
    }
    return 0;
}

/* Purpose: Accept one initialized notification after negotiation.
 * Args: session is mutable; method and params are borrowed.
 * Rets: void.
 * Notes: Other notifications cause neither dispatch nor a reply.
 *        Notification parameters and metadata allow additional fields.
 */
static void notify(host_mcp_session *session, const pj_value *method,
                   const pj_value *params)
{
    const pj_value *meta = pj_get(params, "_meta");
    if (session->phase == MCP_INITIALIZING &&
        equals(method, "notifications/initialized") &&
        (!meta || is(meta, PJ_OBJECT)))
        session->phase = MCP_READY;
}

/* Purpose: Recognize unsolicited MCP responses without replying to them.
 * Args: root is decoded JSON; id is the optional ID as received.
 * Rets: 1 for a response envelope, 0 otherwise.
 */
static int is_response(const pj_value *root, const pj_value *id)
{
    if (!equals(pj_get(root, "jsonrpc"), "2.0"))
        return 0;
    const pj_value *result = pj_get(root, "result");
    const pj_value *error = pj_get(root, "error");
    if (result)
        return valid_id(id) && is(result, PJ_OBJECT) &&
               only(root, KEYS("jsonrpc", "id", "result"));
    const pj_value *code = pj_get(error, "code");
    return (!id || is(id, PJ_NULL) || valid_id(id)) &&
           is(code, PJ_NUMBER) && valid_id(code) &&
           is(pj_get(error, "message"), PJ_STRING) &&
           only(error, KEYS("code", "message", "data")) &&
           only(root, KEYS("jsonrpc", "id", "error"));
}

/* Purpose: Obtain discovery metadata from the shared list operation.
 * Args: doc is a fixed-size output buffer; cap includes the terminator.
 * Rets: JSON length without the final LF, or 0 on failure.
 */
static size_t list_descriptor(char *doc, size_t cap)
{
    FILE *stream = fmemopen(doc, cap, "w");
    if (!stream)
        return 0;
    int written = pkg_list_write_doc(stream, PKG_LIST_JSON);
    if (fclose(stream) != 0 || written != 0)
        return 0;
    size_t size = strlen(doc);
    return size && doc[size - 1] == '\n' ? size - 1 : 0;
}

/* Purpose: Replace any tentative call reply with a tool error.
 * Args: out is bounded; id is validated; message is a fixed diagnostic.
 * Rets: void.
 */
static void tool_error(writer *out, const pj_value *id, const char *message)
{
    begin(out, id);
    out->tool_failed = 1;
    put(out, "\"result\":{\"isError\":true,\"content\":[{\"type\":\"text\","
             "\"text\":");
    quote(out, message, strlen(message));
    put(out, "}]}");
}

/* Purpose: Append one typed inventory row as JSON.
 * Args: out is bounded; row borrows validated inventory strings.
 * Rets: void.
 */
static void write_row(writer *out, const pkg_list_row *row)
{
    put(out, "{\"name\":");
    quote(out, row->name, strlen(row->name));
    put(out, ",\"version\":");
    quote(out, row->version, strlen(row->version));
    put(out, ",\"selection\":");
    const char *selection = pkg_selection_text(row->selection);
    quote(out, selection, strlen(selection));
    put(out, "}");
}

/* Purpose: Append a text copy of the structured result and close the object.
 * Args: out is bounded; start is the offset of the structured result.
 * Rets: void.
 */
static void encode_text(writer *out, size_t start)
{
    size_t size = out->size - start;
    put(out, ",\"content\":[{\"type\":\"text\",\"text\":");
    quote(out, out->data + start, size);
    put(out, "}]}");
}

/* Purpose: Encode the result and matching text without a second buffer.
 * Args: out is bounded; rows are owned by the caller after the lock closes.
 * Rets: void.
 */
static void encode_rows(writer *out, const pkg_list_result *rows)
{
    put(out, "\"result\":{\"structuredContent\":");
    size_t start = out->size;
    put(out, "{\"rows\":[");
    for (size_t i = 0; !out->full && i < rows->count; ++i) {
        if (i)
            put(out, ",");
        write_row(out, &rows->rows[i]);
    }
    put(out, "]}");
    encode_text(out, start);
}

/* Purpose: Run and encode the bounded native list operation.
 * Args: out is started; id and optional arguments are borrowed.
 * Rets: void. Failure emits a tool error, never partial rows.
 */
static void list_call(writer *out, const pj_value *id,
                      const pj_value *arguments)
{
    pkg_list_result rows = {0};
    int status = host_pkg_list_collect_bounded(arguments, &rows);
    if (status == PKG_LIST_OK) {
        encode_rows(out, &rows);
        if (out->full || out->size > HOST_MCP_REPLY_MAX - 2)
            tool_error(out, id, "Package list reply exceeds its byte limit.");
    } else if (status == PKG_LIST_INVALID) {
        tool_error(out, id, "Package list arguments must be an empty object.");
    } else if (status == PKG_LIST_LIMIT) {
        tool_error(out, id, "Package list scan exceeds its work limit.");
    } else {
        tool_error(out, id, "Cannot read the package store.");
    }
    pkg_list_result_free(&rows);
}

/* Purpose: Encode one typed ls row from the shared field definition.
 * Args: out is bounded; row borrows validated names and metadata.
 * Rets: void.
 */
static void write_file_row(writer *out, const struct ls_row *row)
{
    put(out, "{\"name\":");
    quote(out, row->name, strlen(row->name));
    put(out, ",\"type\":");
    quote(out, row->type, strlen(row->type));
    char suffix[128];
    int n = snprintf(suffix, sizeof(suffix),
                     ",\"size\":%" PRIdMAX ",\"mtime\":%" PRIdMAX "}",
                     row->size, row->mtime);
    if (n < 0 || (size_t)n >= sizeof(suffix))
        out->full = 1;
    else
        append(out, suffix, (size_t)n);
}

/* Purpose: Check all path components before opening any directory.
 * Args: path is a decoded NUL-terminated string.
 * Rets: 1 for a nonempty relative path without a parent step, else 0.
 */
static int relative_directory(const char *path)
{
    if (!*path || *path == '/')
        return 0;
    while (*path) {
        size_t size = strcspn(path, "/");
        if (size == 2 && path[0] == '.' && path[1] == '.')
            return 0;
        path += size;
        if (*path)
            ++path;
    }
    return 1;
}

/* Purpose: Open a fresh read cursor below a pinned workspace, without links.
 * Args: workspace is borrowed; path was checked by relative_directory.
 * Rets: An owned DIR cursor, or NULL on failure.
 */
static DIR *files_open(int workspace, const char *path)
{
    char *copy = strdup(path);
    if (!copy)
        return NULL;
    int fd = pkg_child_dir(workspace, ".", 0, 0);
    char *save = NULL;
    for (char *part = strtok_r(copy, "/", &save); part && fd >= 0;
         part = strtok_r(NULL, "/", &save)) {
        if (!strcmp(part, "."))
            continue;
        int next = pkg_child_dir(fd, part, 0, 0);
        if (close(fd) != 0) {
            if (next >= 0)
                close(next);
            next = -1;
        }
        fd = next;
    }
    free(copy);
    if (fd < 0)
        return NULL;
    DIR *dir = fdopendir(fd);
    if (!dir)
        close(fd);
    return dir;
}

/* Purpose: Encode rows, or discard the whole result on an error.
 * Args: out is started; id, provider and its listing are borrowed.
 * Rets: void.
 */
static void encode_file_rows(writer *out, const pj_value *id,
                             const aishell_list_files_v1 *provider,
                             const struct ls_listing *list)
{
    put(out, "\"result\":{\"structuredContent\":");
    size_t start = out->size;
    put(out, "{\"rows\":[");
    for (size_t i = 0; !out->full && i < list->count; ++i) {
        struct ls_row row;
        if (provider->row(&list->entries[i], &row) != 0) {
            tool_error(out, id, "Directory has a name that is not UTF-8.");
            return;
        }
        if (i)
            put(out, ",");
        write_file_row(out, &row);
    }
    put(out, "]}");
    encode_text(out, start);
    if (out->full || out->size > HOST_MCP_REPLY_MAX - 2)
        tool_error(out, id, "Directory list reply exceeds its byte limit.");
}

/* Purpose: Collect one bounded directory from the selected workspace.
 * Args: out is started; id, path, workspace and provider are borrowed.
 * Rets: void. Failure emits a tool error with no rows.
 */
static void files_call(writer *out, const pj_value *id, const char *path,
                       int workspace, const aishell_list_files_v1 *provider)
{
    DIR *dir = files_open(workspace, path);
    if (!dir) {
        tool_error(out, id, "Cannot read the workspace directory.");
        return;
    }
    struct ls_listing list = {0};
    const size_t limit = LIST_FILES_EXAMINED;
    int result = provider->collect(dir, false, &limit, &list);
    int limited = result != 0 && errno == E2BIG;
    if (closedir(dir) != 0)
        result = -1;
    if (limited)
        tool_error(out, id, "Directory scan exceeds its work limit.");
    else if (result != 0)
        tool_error(out, id, "Cannot read the workspace directory.");
    else
        encode_file_rows(out, id, provider, &list);
    provider->release(&list);
}

typedef struct {
    char name[64];
    char summary[256];
    char fallback[128];
} text_input;

/* Purpose: Copy one optional string field while its table is alive.
 * Args: name, summary and fallback borrow metadata; opaque is the output.
 * Rets: 0 on success, -1 on repeated or unsupported metadata.
 */
static int text_input_copy(const char *name, const char *summary,
                           const char *fallback, void *opaque)
{
    text_input *input = opaque;
    if (input->name[0] || !name || !name[0] || !summary || !fallback ||
        strnlen(name, sizeof(input->name)) == sizeof(input->name) ||
        strnlen(summary, sizeof(input->summary)) == sizeof(input->summary) ||
        strnlen(fallback, sizeof(input->fallback)) == sizeof(input->fallback))
        return -1;
    memcpy(input->name, name, strlen(name) + 1);
    memcpy(input->summary, summary, strlen(summary) + 1);
    memcpy(input->fallback, fallback, strlen(fallback) + 1);
    return 0;
}

/* Purpose: Write a tool descriptor from the command and its input metadata.
 * Args: out is bounded; tool and input borrow validated metadata.
 * Rets: void.
 */
static void text_tool_doc(writer *out, const aishell_text_tool_v1 *tool,
                          const text_input *input)
{
    const cmd_spec_t *spec = tool->command;
    put(out, "{\"name\":");
    quote(out, spec->name, strlen(spec->name));
    put(out, ",\"description\":");
    quote(out, spec->summary, strlen(spec->summary));
    put(out, ",\"inputSchema\":{\"type\":\"object\","
             "\"additionalProperties\":false,\"properties\":{");
    quote(out, input->name, strlen(input->name));
    put(out, ":{\"type\":\"string\",\"description\":");
    quote(out, input->summary, strlen(input->summary));
    put(out, ",\"default\":");
    quote(out, input->fallback, strlen(input->fallback));
    put(out, "}}}}");
}

/* Purpose: Execute the text provider without CLI dispatch.
 * Args: out is bounded; id, optional value and provider are borrowed.
 * Rets: void.
 */
static void text_tool_call(writer *out, const pj_value *id, const char *value,
                           const aishell_text_tool_v1 *tool)
{
    char text[HOST_MCP_FRAME_MAX + 32] = "";
    FILE *stream = fmemopen(text, sizeof(text), "w");
    if (!stream) {
        tool_error(out, id, "Cannot open the tool output.");
        return;
    }
    int status = tool->render(stream, value);
    if (fclose(stream) != 0 || status != 0) {
        tool_error(out, id, "Cannot render the tool output.");
        return;
    }
    put(out, "\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
    quote(out, text, strlen(text));
    put(out, "}]}");
}

/* Purpose: Describe the two exact package operations.
 * Args: out is bounded and follows an existing tool entry.
 * Rets: void.
 */
static void package_tool_docs(writer *out)
{
    for (size_t i = 0; i < PACKAGE_TOOL_COUNT; ++i) {
        put(out, ",{\"name\":");
        const char *name = package_tools[i].name;
        quote(out, name, strlen(name));
        put(out, ",\"description\":");
        const char *description = package_tools[i].description;
        quote(out, description, strlen(description));
        put(out, ",\"inputSchema\":{\"type\":\"object\","
                 "\"additionalProperties\":false,"
                 "\"required\":[\"" PACKAGE_NAME "\",\"" PACKAGE_VERSION "\"],"
                 "\"properties\":{\"" PACKAGE_NAME "\":{\"type\":\"string\"},"
                 "\"" PACKAGE_VERSION "\":{\"type\":\"string\"}}}}");
    }
}

/* Purpose: Return a typed outcome without reporting cleanup as rollback.
 * Args: out is bounded; status is the exact selection operation's result.
 * Rets: void.
 */
static void package_result(writer *out, pkg_selection_status status)
{
    static const char *const labels[] = {
        [PKG_SELECTION_OK] = "ok",
        [PKG_SELECTION_INVALID_REQUEST] = "invalid_request",
        [PKG_SELECTION_NOT_FOUND] = "not_found",
        [PKG_SELECTION_VERSION_MISMATCH] = "version_mismatch",
        [PKG_SELECTION_REJECTED] = "rejected",
        [PKG_SELECTION_RESTART_REQUIRED] = "restart_required",
        [PKG_SELECTION_IO_ERROR] = "io_error",
        [PKG_SELECTION_COMMITTED_WITH_ERROR] = "committed_with_error",
    };
    int committed = status == PKG_SELECTION_OK ||
                    status == PKG_SELECTION_COMMITTED_WITH_ERROR;
    const char *label = labels[status];
    put(out, "\"result\":{\"isError\":");
    put(out, status == PKG_SELECTION_OK ? "false" : "true");
    put(out, ",\"content\":[{\"type\":\"text\",\"text\":");
    quote(out, label, strlen(label));
    put(out, "}],\"structuredContent\":{\"status\":");
    quote(out, label, strlen(label));
    put(out, ",\"committed\":");
    put(out, committed ? "true" : "false");
    put(out, ",\"restart_required\":");
    put(out, status == PKG_SELECTION_RESTART_REQUIRED ? "true" : "false");
    put(out, "}}");
}

/* Purpose: Observe the current text-tool route and generated input schema.
 * Args: input receives the schema; initialize it to zero before calling.
 * Rets: A borrowed provider, or NULL if not supported or not visible.
 */
static const aishell_text_tool_v1 *visible_text(text_input *input)
{
    const aishell_text_tool_v1 *tool = module_runtime_text_tool(HELLO_TOOL);
    if (!tool || tool->describe(text_input_copy, input) != 0 || !input->name[0])
        return NULL;
    return tool;
}

/* Purpose: Write the shared tool catalog for discovery and local proposals.
 * Args: out is bounded; base is the pkg_list descriptor; session sets admin
 * visibility; workspace is a borrowed descriptor or -1.
 * Rets: void.
 */
static void tool_catalog(writer *out, const char *base, size_t size,
                         const host_mcp_session *session, int workspace)
{
    put(out, "{\"tools\":[");
    append(out, base, size);
    if (session && session->package_admin) {
        package_tool_docs(out);
        for (size_t i = 0; session->upload_policy && i < UPLOAD_TOOL_COUNT; ++i)
            put(out, host_upload_docs[i]);
    }
    if (workspace >= 0 && module_runtime_list_files()) {
        put(out, ",");
        put(out, files_descriptor);
    }
    text_input input = {0};
    const aishell_text_tool_v1 *text_tool = visible_text(&input);
    if (text_tool) {
        put(out, ",");
        text_tool_doc(out, text_tool, &input);
    }
    put(out, "]}");
}

/* Purpose: Build the non-admin tool catalog without any peer or RPC request.
 * Args: workspace is a borrowed descriptor or -1; reply starts empty.
 * Rets: 0 transfers allocated bytes to reply; -1 leaves reply empty.
 */
int host_mcp_catalog(int workspace, host_mcp_reply *reply)
{
    char descriptor[1024];
    size_t size = list_descriptor(descriptor, sizeof(descriptor));
    writer out = {.data = size ? malloc(HOST_MCP_REPLY_MAX) : NULL};
    if (!out.data)
        return -1;
    tool_catalog(&out, descriptor, size, NULL, workspace);
    if (out.full) {
        free(out.data);
        return -1;
    }
    *reply = (host_mcp_reply){out.data, out.size};
    return 0;
}

/* Purpose: Validate and optionally run one ordinary tool.
 * Args: out/id are reply state (out NULL validates only); name and arguments
 * are borrowed; workspace is a borrowed descriptor or -1.
 * Rets: 1 accepted, 0 rejected. An execution failure is in the reply.
 */
static int ordinary_call(writer *out, const pj_value *id, const pj_value *name,
                         const pj_value *args, int workspace)
{
    const char *error = NULL;
    if (equals(name, LIST_FILES)) {
        const aishell_list_files_v1 *provider =
            workspace >= 0 ? module_runtime_list_files() : NULL;
        if (!provider)
            goto unavailable;
        const pj_value *path = pj_get(args, PATH_KEY);
        if (!only(args, KEYS(PATH_KEY)) ||
            (path && (!is(path, PJ_STRING) || !relative_directory(path->text))))
            error = "Supply a relative directory path without '..'.";
        else if (out)
            files_call(out, id, path ? path->text : ".", workspace, provider);
    } else if (equals(name, HELLO_TOOL)) {
        text_input input = {0};
        const aishell_text_tool_v1 *tool = visible_text(&input);
        if (!tool)
            goto unavailable;
        const pj_value *value = pj_get(args, input.name);
        if (!only(args, KEYS(input.name)) || (value && !is(value, PJ_STRING)))
            error = "Supply only the optional string input.";
        else if (out)
            text_tool_call(out, id, value ? value->text : NULL, tool);
    } else {
        char descriptor[1024];
        size_t size = list_descriptor(descriptor, sizeof(descriptor));
        pj_value *doc = size ? pj_parse(descriptor, size) : NULL;
        const pj_value *tool = pj_get(doc, "name");
        int known = is(tool, PJ_STRING);
        int matches = known && equals(name, tool->text);
        pj_free(doc);
        if (!known) {
            if (out)
                rpc_error(out, id, INTERNAL_ERROR);
            return 0;
        }
        if (!matches)
            goto unavailable;
        pkg_list_request request;
        if (pkg_list_normalize(args && args->child, &request))
            error = "Package list arguments must be an empty object.";
        else if (out)
            list_call(out, id, args);
    }
    if (error && out)
        tool_error(out, id, error);
    return error == NULL;

unavailable:
    if (out)
        rpc_error(out, id, INVALID_PARAMS);
    return 0;
}

/* Purpose: Validate an ordinary proposal, show it, and run only on approval.
 * Args: proposal borrows a validated displayable line; confirm is local input;
 * workspace is borrowed; reply transfers data only on execution.
 * Rets: -1 invalid/error, 0 declined, 1 completed, 2 tool failure.
 */
int host_mcp_proposal(const char *proposal, int (*confirm)(const char *),
                      int workspace, host_mcp_reply *reply)
{
    pj_value *doc = pj_parse(proposal, strlen(proposal));
    const pj_value *name = pj_get(doc, "name");
    const pj_value *args = pj_get(doc, "arguments");
    int result = -1;
    if (!is(doc, PJ_OBJECT) || !only(doc, KEYS("name", "arguments")) ||
        !is(name, PJ_STRING) || !is(args, PJ_OBJECT) ||
        !ordinary_call(NULL, NULL, name, args, workspace))
        goto done;
    result = confirm(proposal);
    if (result != 1)
        goto done;
    result = -1;
    writer out = {.data = malloc(HOST_MCP_REPLY_MAX), .local = 1};
    if (!out.data)
        goto done;
    begin(&out, NULL);
    int accepted = ordinary_call(&out, NULL, name, args, workspace);
    put(&out, "}\n");
    if (!accepted || out.full) {
        free(out.data);
        goto done;
    }
    *reply = (host_mcp_reply){out.data, out.size};
    result = out.tool_failed ? 2 : 1;
done:
    pj_free(doc);
    return result;
}

/* Purpose: Validate and dispatch an exact package operation.
 * Args: out is started; id and arguments are borrowed; index selects a tool.
 * Rets: void.
 */
static void package_call(writer *out, const pj_value *id,
                         const pj_value *arguments, size_t index)
{
    const pj_value *name = pj_get(arguments, PACKAGE_NAME);
    const pj_value *version = pj_get(arguments, PACKAGE_VERSION);
    if (!only(arguments, KEYS(PACKAGE_NAME, PACKAGE_VERSION)) ||
        !is(name, PJ_STRING) || !is(version, PJ_STRING)) {
        rpc_error(out, id, INVALID_PARAMS);
        return;
    }
    pkg_selection_request request = {name->text, version->text};
    package_result(out, package_tools[index].run(request));
}

/* Purpose: Encode an upload outcome without exposing local paths.
 * Args: out receives the reply; result borrows the operation outcome.
 * Rets: void.
 */
static void upload_result(writer *out, const host_upload_result *result)
{
    put(out, "\"result\":{\"isError\":");
    put(out, !strcmp(result->status, "ok") ? "false" : "true");
    put(out, ",\"content\":[{\"type\":\"text\",\"text\":");
    quote(out, result->status, strlen(result->status));
    put(out, "}],\"structuredContent\":{\"status\":");
    quote(out, result->status, strlen(result->status));
    put(out, ",\"committed\":");
    put(out, result->committed ? "true" : "false");
    if (result->id[0]) {
        put(out, ",\"upload_id\":");
        quote(out, result->id, strlen(result->id));
    }
    if (result->committed) {
        put(out, ",\"name\":");
        quote(out, result->release.name, strlen(result->release.name));
        put(out, ",\"version\":");
        quote(out, result->release.version, strlen(result->release.version));
    }
    put(out, "}}");
}

/* Purpose: Discover or call the supported tools.
 * Args: out is started; id, params and workspace are borrowed.
 *       call selects execution; session owns admin and upload state.
 * Rets: void.
 */
static void tools(writer *out, const pj_value *id, const pj_value *params,
                  int call, int workspace, host_mcp_session *session)
{
    const pj_value *name = pj_get(params, "name");
    const pj_value *arguments = pj_get(params, "arguments");
    const char *const *allowed = call ? KEYS("name", "arguments", "_meta") :
                                        KEYS("_meta");
    if (!only(params, allowed) || !meta_valid(params) ||
        (call && !is(name, PJ_STRING)) ||
        (arguments && !is(arguments, PJ_OBJECT))) {
        rpc_error(out, id, INVALID_PARAMS);
        return;
    }
    for (size_t i = 0; call && i < PACKAGE_TOOL_COUNT; ++i) {
        if (!equals(name, package_tools[i].name))
            continue;
        if (session->package_admin)
            package_call(out, id, arguments, i);
        else
            rpc_error(out, id, INVALID_PARAMS);
        return;
    }
    int upload_enabled = session->package_admin && session->upload_policy;
    for (size_t i = 0; call && i < UPLOAD_TOOL_COUNT; ++i) {
        if (!equals(name, host_upload_names[i]))
            continue;
        if (upload_enabled) {
            host_upload_result result = host_upload_call(
                session->upload_policy, &session->upload, i, arguments);
            upload_result(out, &result);
        } else {
            rpc_error(out, id, INVALID_PARAMS);
        }
        return;
    }
    if (call) {
        ordinary_call(out, id, name, arguments, workspace);
        return;
    }
    char descriptor[1024];
    size_t size = list_descriptor(descriptor, sizeof(descriptor));
    if (size == 0) {
        rpc_error(out, id, INTERNAL_ERROR);
    } else {
        put(out, "\"result\":");
        tool_catalog(out, descriptor, size, session, workspace);
    }
}

/* Purpose: Dispatch one validated JSON-RPC request.
 * Args: out is started; session, method, id, params and workspace are borrowed.
 * Rets: 1 to advance to initializing after a complete reply, 0 otherwise.
 */
static int dispatch(writer *out, host_mcp_session *session,
                    const pj_value *method, const pj_value *id,
                    const pj_value *params, int workspace)
{
    if (equals(method, "initialize"))
        return initialize(out, session, id, params);
    if (equals(method, "ping")) {
        if (only(params, KEYS("_meta")) && meta_valid(params))
            put(out, "\"result\":{}");
        else
            rpc_error(out, id, INVALID_PARAMS);
    } else if (equals(method, "notifications/initialized")) {
        rpc_error(out, id, INVALID_REQUEST);
    } else if (session->phase != MCP_READY) {
        rpc_error(out, id, NOT_READY);
    } else if (equals(method, "tools/list")) {
        tools(out, id, params, 0, workspace, session);
    } else if (equals(method, "tools/call")) {
        tools(out, id, params, 1, workspace, session);
    } else {
        rpc_error(out, id, NOT_FOUND);
    }
    return 0;
}

/* Purpose: Handle one complete MCP frame without transport or store output.
 * Args: session is mutable; workspace is borrowed or -1;
 *       frame and size specify the payload;
 *       reply starts empty and owns data only on HOST_MCP_REPLY.
 * Rets: A complete reply, silence, oversized input or local failure.
 */
host_mcp_status host_mcp_handle(host_mcp_session *session, int workspace,
                                const char *frame, size_t size,
                                host_mcp_reply *reply)
{
    if (size > HOST_MCP_FRAME_MAX)
        return HOST_MCP_OVERSIZE;
    int newline = frame && memchr(frame, '\n', size);
    pj_value *root = newline ? NULL : pj_parse(frame, size);
    int no_memory = !newline && root == NULL && errno == ENOMEM;
    const pj_value *id = pj_get(root, "id");
    const pj_value *method = pj_get(root, "method");
    const pj_value *params = pj_get(root, "params");
    int valid = equals(pj_get(root, "jsonrpc"), "2.0") &&
                is(method, PJ_STRING) && (!id || valid_id(id)) &&
                (!params || is(params, PJ_OBJECT)) &&
                only(root, KEYS("jsonrpc", "id", "method", "params"));
    if (valid && !id) {
        notify(session, method, params);
        pj_free(root);
        return HOST_MCP_SILENT;
    }
    if (!method && is_response(root, id)) {
        pj_free(root);
        return HOST_MCP_SILENT;
    }

    writer out = {.data = malloc(HOST_MCP_REPLY_MAX + 1)};
    if (!out.data) {
        pj_free(root);
        return HOST_MCP_FAILED;
    }
    if (!valid_id(id))
        id = NULL;
    int advance = 0;
    if (!root)
        rpc_error(&out, NULL, no_memory ? INTERNAL_ERROR : PARSE_ERROR);
    else if (!valid)
        rpc_error(&out, id, INVALID_REQUEST);
    else {
        begin(&out, id);
        advance = dispatch(&out, session, method, id, params, workspace);
    }
    put(&out, "}\n");
    pj_free(root);
    if (out.full) {
        free(out.data);
        return HOST_MCP_FAILED;
    }
    if (advance)
        session->phase = MCP_INITIALIZING;
    out.data[out.size] = '\0';
    *reply = (host_mcp_reply){out.data, out.size};
    return HOST_MCP_REPLY;
}
