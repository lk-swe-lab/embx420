/* Summary: Handle MCP requests and build replies.
 * Purpose: Let clients find and call the tools that AiShell exposes.
 *
 * Processing sequence:
 * 1. Build descriptors for the explicit tool set, not all loaded commands.
 *    Share this catalog between local proposals and MCP tools/list.
 * 2. For MCP, accept a complete frame from an authenticated transport peer.
 *    Check the JSON-RPC envelope, then apply the session lifecycle rules.
 * 3. Validate tool names and arguments. Check admin policy and workspace
 *    availability before calling the selected native operation.
 * 4. Encode a bounded result or error. Transfer reply bytes to the caller.
 *
 * AiShell can list its own tools without opening a connection.                                                                                                               │
 * For an @ request, AiShell checks the suggested call and asks you to type yes 
 * before execution.                                                                             │
 * An external MCP client does not get that local prompt. Its calls follow the 
 * connection’s permissions.                                                                      │
 * Separate transport code checks the client’s identity and moves messages.                                                                                                   │
 * Tools run with AiShell’s permissions. 
 * These checks do not place tool code in a protected container.  
 */

#define _GNU_SOURCE
#include "host_mcp.h"       /* Session, frame and reply limits. */
#include "host_pkg_list.h"  /* Bounded inventory and row ownership. */
#include "host_pkg_selection.h" /* Exact activation and deactivation. */
#include "module_runtime.h" /* Visible ls and text tool providers. */
#include "pkg_json.h"       /* pj_parse, pj_free, pj_get, pj_value. */
#include "pkg_list.h"       /* pkg_list_write_doc, pkg_selection_text. */
#include <dirent.h>         /* DIR, fdopendir, closedir. */
#include <errno.h>          /* errno, ENOMEM, E2BIG. */
#include <inttypes.h>       /* PRIdMAX. */
#include <stdio.h>          /* FILE, fmemopen, fclose, snprintf. */
#include <stdlib.h>         /* malloc, free. */
#include <string.h>         /* memchr, memcpy, strcmp, strlen, strspn,
                             strcspn, strdup, strtok_r. */
#include <fcntl.h> /* open, O_PATH, O_NOFOLLOW, O_CLOEXEC. */
#include <linux/openat2.h> /* open_how and RESOLVE_* flags. */
#include <sys/syscall.h> /* SYS_openat2. */
#include <unistd.h>         /* close. */

#define MCP_VERSION "2025-11-25"
#define KEYS(...) (const char *const[]){__VA_ARGS__, NULL}
#define LIST_FILES "list_files"
#define HELLO_TOOL "hello"
#define PATH_KEY "path"
#define LIST_FILES_EXAMINED 256u

#define FILES_OUTPUT_SCHEMA \
    "{\"type\":\"object\",\"additionalProperties\":false," \
    "\"properties\":{\"rows\":{\"type\":\"array\",\"items\":{" \
    "\"type\":\"object\",\"additionalProperties\":false,\"properties\":{" \
    "\"name\":{\"type\":\"string\"},\"type\":{\"type\":\"string\"}," \
    "\"size\":{\"type\":\"integer\"},\"mtime\":{\"type\":\"integer\"}}," \
    "\"required\":[\"name\",\"type\",\"size\",\"mtime\"]}}}," \
    "\"required\":[\"rows\"]}"

static const char files_descriptor[] =
    "{\"name\":\"" LIST_FILES "\","
    "\"description\":\"List visible entries in a workspace directory.\","
    "\"inputSchema\":{\"type\":\"object\",\"additionalProperties\":false,"
    "\"properties\":{\"" PATH_KEY "\":{\"type\":\"string\",\"minLength\":1,"
        "\"maxLength\":1024,\"default\":\".\","
        "\"description\":\"Relative directory path. "
        "No parent steps or symbolic links.\"}}},"
    "\"outputSchema\":" FILES_OUTPUT_SCHEMA ","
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
    {"pkg_uninstall", "Remove an exact inactive owned package version.", NULL},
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

/* Keep tentative JSON in memory. If the limit is exceeded, do not send a
 * truncated result. local omits the RPC envelope for proposal results;
 * tool_failed distinguishes execution failure from proposal rejection.
 */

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
 * Notes: Keep integer ID bytes unchanged, even outside machine ranges.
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
 * Notes: Reuse the native operation's descriptor; do not copy its schema.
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
    /* A tool failure is a result with isError, not a JSON-RPC error. */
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
    /* Quote the same JSON bytes so text and structured rows stay in sync. */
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
 * Notes: Resolve the complete path beneath the pinned descriptor with
 * openat2. A fresh cursor does not reuse the workspace offset.
 */
/* Purpose: Resolve one complete path beneath the pinned workspace.
 * Args: root/path are borrowed; flags select only pinned or directory access.
 * Rets: Owned descriptor or -1. Missing kernel support fails closed.
 */
static int fs_beneath_open(int root, const char *path, uint64_t flags)
{
    if (strlen(path) > 1024 || !relative_directory(path)) {
        errno = EINVAL;
        return -1;
    }
#ifdef SYS_openat2
    struct open_how how = {
        .flags = flags,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS |
                   RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV
    };
    return (int)syscall(SYS_openat2, root, path, &how, sizeof(how));
#else
    (void)root;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

static DIR *files_open(int workspace, const char *path)
{
    int fd = fs_beneath_open(workspace, path, O_RDONLY | O_DIRECTORY |
                                             O_CLOEXEC | O_NOFOLLOW |
                                             O_NONBLOCK);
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
    /* The provider counts examined entries, including hidden entries. */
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
 * Notes: The describe callback lends strings only during the visit. Copy
 * them before it returns so catalog writing can use them safely.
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
    /* The command supplies name/help; describe supplies one string input.
     * This schema advertises the contract. ordinary_call checks actual input.
     */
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
 * Notes: Runtime lookup checks ABI size/version and command identity. It
 * does not load a package or turn arbitrary CLI commands into MCP tools.
 */
static const aishell_text_tool_v1 *visible_text(text_input *input)
{
    const aishell_text_tool_v1 *tool = module_runtime_text_tool(HELLO_TOOL);
    if (
        !tool || tool->describe(text_input_copy, input) != 0 || !input->name[0]
    ) {
        return NULL;
    }
    return tool;
}

/* Purpose: Open only a pinned no-link resource beneath the workspace.
 * Args: root is borrowed; path is relative; readable selects regular bytes.
 * Rets: Owned descriptor, or -1. Never reopen the original pathname.
 */
static int fs_resource(int root, const char *path, int readable)
{
    int pin = fs_beneath_open(root, path, O_PATH | O_CLOEXEC | O_NOFOLLOW);
    if (pin < 0)
        return -1;
    struct stat info;
    if (fstat(pin, &info) ||
        (readable && !S_ISREG(info.st_mode)) ||
        (!S_ISREG(info.st_mode) && !S_ISDIR(info.st_mode) &&
         !S_ISLNK(info.st_mode)) ||
        (S_ISREG(info.st_mode) && info.st_nlink != 1)) {
        close(pin);
        errno = EINVAL;
        return -1;
    }
    if (!readable)
        return pin;
    char proc[64];
    int length = snprintf(proc, sizeof(proc), "/proc/self/fd/%d", pin);
    int fd = length > 0 && (size_t)length < sizeof(proc) ?
             open(proc, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1;
    struct stat after;
    if (fd >= 0 && (fstat(fd, &after) ||
                    after.st_dev != info.st_dev ||
                    after.st_ino != info.st_ino)) {
        close(fd);
        fd = -1;
    }
    if (close(pin) && fd >= 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

/* Purpose: Admit a single non-special workspace child name.
 * Args: value is decoded JSON. Rets: 1 valid leaf, 0 otherwise.
 */
static int fs_leaf(const pj_value *value)
{
    return is(value, PJ_STRING) && *value->text &&
           strlen(value->text) <= 255 && !strchr(value->text, '/') &&
           strcmp(value->text, ".") && strcmp(value->text, "..");
}

static const char *const fs_names[] = {
    "pwd", "cat", "head", "tail", "stat", "mkdir", "touch", "cp", "mv"
};
#define FS_TOOL_COUNT (sizeof(fs_names) / sizeof(fs_names[0]))

/* Purpose: Restrict typed capabilities to the selected filesystem allowlist.
 * Args: name is borrowed. Rets: Current package provider or NULL.
 */
static const aishell_fs_tool_v1 *visible_fs(const char *name)
{
    for (size_t i = 0; i < FS_TOOL_COUNT; ++i)
        if (!strcmp(name, fs_names[i]))
            return module_runtime_fs_tool(name);
    return NULL;
}

/* Purpose: Describe the structured result family carried by the typed ABI.
 * Args: out is bounded; kind is a validated provider operation. Rets: void.
 */
static void fs_output_doc(writer *out, aishell_fs_kind kind)
{
    put(out, "{\"type\":\"object\",\"additionalProperties\":false,");
    if (kind == AISHELL_FS_IDENTITY) {
        put(out, "\"properties\":{\"path\":{\"type\":\"string\","
                 "\"enum\":[\".\"]},"
                 "\"scope\":{\"type\":\"string\",\"enum\":[\"workspace\"]}},"
                 "\"required\":[\"path\",\"scope\"]}");
    } else if (kind == AISHELL_FS_STAT) {
        put(out, "\"properties\":{\"type\":{\"type\":\"string\"},"
                 "\"size\":{\"type\":\"integer\"},"
                 "\"mode\":{\"type\":\"integer\",\"minimum\":0},"
                 "\"mtime\":{\"type\":\"integer\"}},"
                 "\"required\":[\"type\",\"size\",\"mode\",\"mtime\"]}");
    } else if (kind >= AISHELL_FS_CREATE) {
        put(out, "\"properties\":{\"status\":{\"type\":\"string\","
                 "\"enum\":[\"ok\",\"exists\",\"io_error\"]},"
                 "\"committed\":{\"type\":\"boolean\"}},"
                 "\"required\":[\"status\",\"committed\"]}");
    } else {
        put(out, "\"properties\":{\"encoding\":{\"type\":\"string\","
                 "\"enum\":[\"base64\"]},\"data\":{\"type\":\"string\"},"
                 "\"bytes\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":");
        char limit[32];
        snprintf(limit, sizeof(limit), "%u", AISHELL_FS_BYTES_MAX);
        put(out, limit);
        put(out, "}},\"required\":[\"encoding\",\"data\",\"bytes\"]}");
    }
}

/* Purpose: Derive schemas from the module's typed operation contract.
 * Args: out is bounded; p is a borrowed live provider. Rets: void.
 */
static void fs_tool_doc(writer *out, const aishell_fs_tool_v1 *p)
{
    put(out, ",{\"name\":");
    quote(out, p->command->name, strlen(p->command->name));
    put(out, ",\"description\":");
    quote(out, p->description, strlen(p->description));
    put(out, ",\"inputSchema\":{\"type\":\"object\","
             "\"additionalProperties\":false,\"properties\":{");
    if (p->kind != AISHELL_FS_IDENTITY)
        put(out, "\"path\":{\"type\":\"string\",\"minLength\":1,"
                 "\"maxLength\":1024}");
    if (p->kind >= AISHELL_FS_COPY)
        put(out, ",\"destination\":{\"type\":\"string\",\"minLength\":1,"
                 "\"maxLength\":255}");
    if (p->kind == AISHELL_FS_LINES)
        put(out, ",\"lines\":{\"type\":\"integer\",\"minimum\":0,"
                 "\"maximum\":256,\"default\":10}");
    put(out, "}");
    if (p->kind >= AISHELL_FS_COPY)
        put(out, ",\"required\":[\"path\",\"destination\"]");
    else if (p->kind != AISHELL_FS_IDENTITY)
        put(out, ",\"required\":[\"path\"]");
    put(out, "},\"outputSchema\":");
    fs_output_doc(out, p->kind);
    if (p->kind < AISHELL_FS_CREATE)
        put(out, ",\"annotations\":{\"readOnlyHint\":true}}");
    else {
        put(out, ",\"annotations\":{\"readOnlyHint\":false,"
                 "\"destructiveHint\":");
        put(out, p->kind == AISHELL_FS_MOVE ? "true}}" : "false}}");
    }
}

/* Purpose: Encode arbitrary bytes without a UTF-8 conversion.
 * Args: out is bounded; data supplies size borrowed bytes. Rets: void.
 */
static void fs_base64(writer *out, const unsigned char *data, size_t size)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < size; i += 3) {
        unsigned int value = (unsigned int)data[i] << 16;
        size_t left = size - i;
        if (left > 1)
            value |= (unsigned int)data[i + 1] << 8;
        if (left > 2)
            value |= data[i + 2];
        char block[] = {alphabet[(value >> 18) & 63],
                        alphabet[(value >> 12) & 63],
                        left > 1 ? alphabet[(value >> 6) & 63] : '=',
                        left > 2 ? alphabet[value & 63] : '='};
        append(out, block, sizeof(block));
    }
}

/* Purpose: Lend validated resources to one real package operation.
 * Args: out/id select reply state; p/path/destination are borrowed;
 * lines is validated; workspace is a pinned directory. Rets: void.
 * Notes: A failure after publication must retain committed=true.
 */
static void fs_tool_call(writer *out, const pj_value *id,
                         const aishell_fs_tool_v1 *p,
                         const char *path, const char *destination,
                         size_t lines, int workspace)
{
    if (p->kind >= AISHELL_FS_CREATE) {
        aishell_fs_result result = {0};
        int source = p->kind >= AISHELL_FS_COPY ?
                     fs_resource(workspace, path,
                                 p->kind == AISHELL_FS_COPY) : -1;
        int status = p->kind >= AISHELL_FS_COPY && source < 0 ? -1 :
                     p->write(workspace, path, destination, source, &result);
        int error = errno;
        if (source >= 0 && close(source)) {
            status = -1;
            error = errno;
        }
        const char *label = status == 0 ? "ok" :
                            error == EEXIST ? "exists" : "io_error";
        put(out, "\"result\":{");
        if (status)
            put(out, "\"isError\":true,");
        put(out, "\"structuredContent\":");
        size_t start = out->size;
        put(out, "{\"status\":");
        quote(out, label, strlen(label));
        put(out, result.committed ? ",\"committed\":true}" :
                                     ",\"committed\":false}");
        encode_text(out, start);
        return;
    }
    int fd = p->kind == AISHELL_FS_IDENTITY ? -1 :
             fs_resource(workspace, path, p->kind != AISHELL_FS_STAT);
    aishell_fs_result result = {0};
    int status = p->kind != AISHELL_FS_IDENTITY && fd < 0 ? -1 :
                 p->run(fd < 0 ? workspace : fd, lines, &result);
    if (fd >= 0 && close(fd))
        status = -1;
    if (status || result.length > AISHELL_FS_BYTES_MAX) {
        tool_error(out, id,
                   "Workspace operation failed or exceeded its limit.");
        return;
    }
    put(out, "\"result\":{\"structuredContent\":");
    size_t start = out->size;
    if (p->kind == AISHELL_FS_IDENTITY)
        put(out, "{\"path\":\".\",\"scope\":\"workspace\"}");
    else if (p->kind == AISHELL_FS_STAT) {
        put(out, "{\"type\":");
        quote(out, result.type, strlen(result.type));
        char fields[256];
        snprintf(fields, sizeof(fields),
                 ",\"size\":%" PRIdMAX ",\"mode\":%u,\"mtime\":%" PRIdMAX "}",
                 (intmax_t)result.info.st_size,
                 (unsigned int)(result.info.st_mode & 07777),
                 (intmax_t)result.info.st_mtime);
        put(out, fields);
    } else {
        put(out, "{\"encoding\":\"base64\",\"data\":\"");
        fs_base64(out, result.data, result.length);
        char suffix[64];
        snprintf(suffix, sizeof(suffix), "\",\"bytes\":%zu}", result.length);
        put(out, suffix);
    }
    encode_text(out, start);
}

/* Purpose: Write the shared tool catalog for discovery and local proposals.
 * Args: out is bounded; base is the pkg_list descriptor; session sets admin
 * visibility; workspace is a borrowed descriptor or -1.
 * Rets: void.
 */
static void tool_catalog(
    writer *out, 
    const char *base, 
    size_t size,
    const host_mcp_session *session, 
    int workspace, int fs_writes
) {
    /* pkg_list is the base host tool. Admin tools need a session; uploads
     * also need an approved policy. Local catalog callers pass no session.
     */
    put(out, "{\"tools\":[");
    append(out, base, size);

    if (session && session->package_admin) {
        package_tool_docs(out);
        for (
            size_t i = 0; session->upload_policy && i < UPLOAD_TOOL_COUNT; ++i
        ) {
            put(out, host_upload_docs[i]);
        }
    }
    
    if (workspace >= 0 && module_runtime_list_files()) {
        /* Both a pinned workspace and the visible ls provider are required. */
        put(out, ",");
        put(out, files_descriptor);
    }
    
    for (size_t i = 0; workspace >= 0 && i < FS_TOOL_COUNT; ++i) {
        const aishell_fs_tool_v1 *p = visible_fs(fs_names[i]);
        if (p && (p->kind < AISHELL_FS_CREATE || fs_writes))
            fs_tool_doc(out, p);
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
 * Notes: Return the tools object only, without a JSON-RPC result envelope.
 * Catalog construction describes tools; it does not execute their operations.
 */
int host_mcp_catalog(int workspace, host_mcp_reply *reply)
{
    return host_mcp_catalog_policy(workspace, 0, reply);
}

int host_mcp_catalog_policy(int workspace, int fs_writes, host_mcp_reply *reply)
{
    char descriptor[1024];
    size_t size = list_descriptor(descriptor, sizeof(descriptor));
    writer out = {.data = size ? malloc(HOST_MCP_REPLY_MAX) : NULL};
    if (!out.data)
        return -1;
    tool_catalog(&out, descriptor, size, NULL, workspace, fs_writes);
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
 * Notes: The same checks serve proposals and MCP calls. A NULL writer checks
 * availability and input only; it does not call the tool operation.
 */
static int ordinary_call(writer *out, const pj_value *id, const pj_value *name,
                         const pj_value *args, int workspace, int fs_writes)
{
    const char *error = NULL;
    const aishell_fs_tool_v1 *fs = visible_fs(name->text);
    if (fs) {
        if (workspace < 0 || (fs->kind >= AISHELL_FS_CREATE && !fs_writes))
            goto unavailable;
        const pj_value *path = pj_get(args, PATH_KEY);
        int identity = fs->kind == AISHELL_FS_IDENTITY;
        int counted = fs->kind == AISHELL_FS_LINES;
        const pj_value *count = pj_get(args, "lines");
        size_t lines = 10;
        int valid_count = 1;
        if (count) {
            valid_count = counted && is(count, PJ_NUMBER) &&
                          strlen(count->text) <= 3 && *count->text &&
                          count->text[strspn(count->text, "0123456789")] == 0;
            if (valid_count) {
                lines = (size_t)strtoul(count->text, NULL, 10);
                valid_count = lines <= AISHELL_FS_LINES_MAX;
            }
        }
        int pair = fs->kind >= AISHELL_FS_COPY;
        const pj_value *dest = pj_get(args, "destination");
        int leaf = fs->kind == AISHELL_FS_CREATE || fs->kind == AISHELL_FS_MOVE;
        if ((leaf && !fs_leaf(path)) || (pair && !fs_leaf(dest)) ||
            !valid_count || (identity && !only(args, KEYS(NULL))) ||
            (!identity && (!only(args, counted ? KEYS(PATH_KEY, "lines") :
                         pair ? KEYS(PATH_KEY, "destination") :
                                KEYS(PATH_KEY)) ||
             !is(path, PJ_STRING) || !relative_directory(path->text) ||
             strlen(path->text) > 1024)))
            error = "Supply the documented workspace inputs only.";
        else if (out)
            fs_tool_call(out, id, fs, path ? path->text : ".",
                         dest ? dest->text : NULL, lines, workspace);
    } else if (equals(name, LIST_FILES)) {
        const aishell_list_files_v1 *provider =
            workspace >= 0 ? module_runtime_list_files() : NULL;
        if (!provider)
            goto unavailable;
        const pj_value *path = pj_get(args, PATH_KEY);
        if (!only(args, KEYS(PATH_KEY)) ||
            (path && (!is(path, PJ_STRING) || !relative_directory(path->text) ||
                      strlen(path->text) > 1024)))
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
        /* Resolve the inventory name from its shared descriptor as well. */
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
 * Args: proposal borrows a validated displayable line; confirm borrows that
 * line and the live MCP description for the duration of local input;
 * workspace is borrowed; reply transfers data only on execution.
 * Rets: -1 invalid/error, 0 declined, 1 completed, 2 tool failure.
 */
int host_mcp_proposal(const char *proposal,
                      int (*confirm)(const char *, const char *),
                      int workspace, host_mcp_reply *reply)
{
    return host_mcp_proposal_policy(proposal, confirm, workspace, 0, reply);
}

int host_mcp_proposal_policy(const char *proposal,
                      int (*confirm)(const char *, const char *),
                      int workspace, int fs_writes, host_mcp_reply *reply)
{
    pj_value *doc = pj_parse(proposal, strlen(proposal));
    pj_value *catalog_doc = NULL;
    const pj_value *name = pj_get(doc, "name");
    const pj_value *args = pj_get(doc, "arguments");
    int result = -1;
    if (!is(doc, PJ_OBJECT) || !only(doc, KEYS("name", "arguments")) ||
        !is(name, PJ_STRING) || !is(args, PJ_OBJECT) ||
        !ordinary_call(NULL, NULL, name, args, workspace, fs_writes))
        goto done;
    /* Resolve help from the current non-admin catalog, not proposal text. */
    host_mcp_reply catalog = {0};
    if (host_mcp_catalog_policy(workspace, fs_writes, &catalog) != 0)
        goto done;
    catalog_doc = pj_parse(catalog.data, catalog.size);
    free(catalog.data);
    const pj_value *tools = pj_get(catalog_doc, "tools");
    const pj_value *description = NULL;
    if (!is(tools, PJ_ARRAY))
        goto done;
    for (const pj_value *tool = tools->child; tool; tool = tool->next) {
        if (equals(pj_get(tool, "name"), name->text)) {
            description = pj_get(tool, "description");
            break;
        }
    }
    if (!is(description, PJ_STRING))
        goto done;
    /* Only approval of this exact proposal permits the execution pass. */
    result = confirm(proposal, description->text);
    if (result != 1)
        goto done;
    result = -1;
    writer out = {.data = malloc(HOST_MCP_REPLY_MAX), .local = 1};
    if (!out.data)
        goto done;
    begin(&out, NULL);
    /* Check the live route and arguments again before running the tool. */
    int accepted = ordinary_call(&out, NULL, name, args, workspace, fs_writes);
    put(&out, "}\n");
    if (!accepted || out.full) {
        free(out.data);
        goto done;
    }
    *reply = (host_mcp_reply){out.data, out.size};
    result = out.tool_failed ? 2 : 1;
done:
    pj_free(catalog_doc);
    pj_free(doc);
    return result;
}

/* Purpose: Encode commit truth. Keep local diagnostics private.
 * Args: out is bounded; result comes from the shared host transaction.
 * Rets: void.
 */
static void uninstall_result(writer *out, pkg_remove_result result)
{
    static const char *const labels[] = {
        [PKG_REMOVE_OK] = "ok",
        [PKG_REMOVE_INVALID_REQUEST] = "invalid_request",
        [PKG_REMOVE_NOT_FOUND] = "not_found",
        [PKG_REMOVE_ACTIVE] = "active",
        [PKG_REMOVE_REJECTED] = "rejected",
        [PKG_REMOVE_IO_ERROR] = "io_error",
        [PKG_REMOVE_COMMITTED_WITH_ERROR] = "committed_with_error",
    };
    const char *label = labels[result.status];
    put(out, "\"result\":{\"isError\":");
    put(out, result.status == PKG_REMOVE_OK ? "false" : "true");
    put(out, ",\"content\":[{\"type\":\"text\",\"text\":");
    quote(out, label, strlen(label));
    put(out, "}],\"structuredContent\":{\"status\":");
    quote(out, label, strlen(label));
    put(out, ",\"committed\":");
    put(out, result.committed ? "true" : "false");
    put(out, ",\"cleanup_pending\":");
    put(out, result.cleanup_pending ? "true" : "false");
    put(out, ",\"restart_required\":");
    put(out, result.restart_required ? "true" : "false");
    put(out, "}}");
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
    /* The core checks exact tokens and owns the transaction. */
    if (!package_tools[index].run)
        uninstall_result(out, host_pkg_uninstall_exact(request,
                                                       PKG_REMOVE_INACTIVE));
    else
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
    /* A guessed admin tool name cannot bypass the discovery policy. */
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
        /* Ordinary MCP calls execute here without local proposal approval. */
        ordinary_call(out, id, name, arguments, workspace, session->fs_writes);
        return;
    }
    char descriptor[1024];
    size_t size = list_descriptor(descriptor, sizeof(descriptor));
    if (size == 0) {
        rpc_error(out, id, INTERNAL_ERROR);
    } else {
        put(out, "\"result\":");
        tool_catalog(out, descriptor, size, session, workspace,
                     session->fs_writes);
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
        /* initialize plus notifications/initialized must precede tools. */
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
 * Notes: The caller admits peers and strips the frame LF. No socket or
 * credential access occurs here. The caller must free a transferred reply.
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
    /* Envelope checks precede lifecycle and tool-specific validation. */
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
        /* Advance only after the initialize reply fits in the buffer. */
        session->phase = MCP_INITIALIZING;
    out.data[out.size] = '\0';
    *reply = (host_mcp_reply){out.data, out.size};
    return HOST_MCP_REPLY;
}
