/* Purpose: Stage only bounded, locally approved native directory bundles. */
#define _GNU_SOURCE
#include "host_upload.h"   /* Policy, result and upload operations. */
#include "host_pkg_selection.h" /* Host-guarded owned publication. */
#include "pkg_fs.h"        /* Safe directory walks and file reads. */
#include "pkg_inventory.h" /* pkg_native_record, pkg_record_status. */
#include "pkg_json.h"      /* pj_parse, pj_get, pj_free. */
#include "pkg_schema.h"    /* pkg_manifest_valid, pkg_array_has, paths. */
#include <errno.h>         /* errno, EINTR, ENOENT. */
#include <fcntl.h>         /* openat, fcntl, O_*, AT_*. */
#include <openssl/evp.h>   /* Incremental SHA-256. */
#include <stdio.h>         /* snprintf. */
#include <stdlib.h>        /* calloc, free. */
#include <string.h>        /* strcmp, strlen, memcpy, strrchr, memcmp. */
#include <sys/random.h>    /* getrandom, GRND_NONBLOCK. */
#include <sys/stat.h>      /* fstat, fstatat, mkdirat, fchmod, fchmodat. */
#include <time.h>          /* clock_gettime, CLOCK_MONOTONIC. */
#include <unistd.h>        /* close, write, unlinkat, geteuid. */

#define STAGE ".mcp-upload"
#define FILE_LIMIT 16u
#define BYTE_LIMIT 2097152u
#define PATH_LIMIT 128u
#define CHUNK_LIMIT 1024u
#define HOST_UPLOAD_TTL_MS 60000

#define OBJECT "\"type\":\"object\",\"additionalProperties\":false,"
#define STRING "{\"type\":\"string\"}"
#define NUMBER "{\"type\":\"integer\",\"minimum\":0}"
#define ID "\"upload_id\""
#define ID_SCHEMA "{\"type\":\"string\",\"pattern\":\"^[0-9a-f]{32}$\"}"
#define DOC(name, description) \
    ", {\"name\":\"" name "\",\"description\":\"" description \
    "\",\"inputSchema\":{" OBJECT
#define ID_DOC(name, description) DOC(name, description) \
    "\"required\":[" ID "],\"properties\":{" ID ":" ID_SCHEMA "}}}"

const char *const host_upload_names[UPLOAD_TOOL_COUNT] = {
    "pkg_upload_begin", "pkg_upload_chunk", "pkg_upload_finish",
    "pkg_upload_abort", "pkg_install",
};
const char *const host_upload_docs[UPLOAD_TOOL_COUNT] = {
    DOC("pkg_upload_begin", "Begin one locally approved upload.")
    "\"required\":[\"files\"],\"properties\":{\"files\":{\"type\":\"array\","
    "\"minItems\":1,\"maxItems\":16,\"items\":{" OBJECT
    "\"required\":[\"path\",\"size\"],\"properties\":{\"path\":" STRING
    ",\"size\":" NUMBER "}}}}}}",
    DOC("pkg_upload_chunk", "Append up to 1024 bytes as lowercase hex.")
    "\"required\":[" ID ",\"file_id\",\"offset\",\"data\"],\"properties\":{" ID
    ":" ID_SCHEMA ",\"file_id\":" NUMBER ",\"offset\":" NUMBER
    ",\"data\":{\"type\":\"string\",\"pattern\":\"^([0-9a-f]{2})+$\","
    "\"maxLength\":2048}}}}",
    ID_DOC("pkg_upload_finish", "Check the digest and native bundle data."),
    ID_DOC("pkg_upload_abort", "Discard this upload."),
    ID_DOC("pkg_install", "Install a finished upload without activation."),
};

typedef struct {
    char path[PATH_LIMIT + 1];
    size_t size;
} upload_file;

struct host_upload {
    int parent, pin, dir, file, finished;
    int have_identity;
    int64_t due;
    char id[33];
    struct stat identity;
    size_t count, index, offset;
    EVP_MD_CTX *hash;
    upload_file files[FILE_LIMIT];
};

/* Purpose: Decode one ASCII lowercase hexadecimal digit.
 * Args: c is one byte. Rets: Digit or -1.
 */
static int hex(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Purpose: Decode pairs of lowercase hexadecimal digits.
 * Args: text has 2*n bytes available; out has room for n bytes.
 * Rets: 0 on success or -1 on malformed input.
 */
static int decode(const char *text, unsigned char *out, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        int high = hex(text[i * 2]), low = hex(text[i * 2 + 1]);
        if (high < 0 || low < 0)
            return -1;
        out[i] = (unsigned char)(high * 16 + low);
    }
    return 0;
}

/* Purpose: Snapshot local approval at listener start, never from the peer.
 * Args: policy is output; directory borrows the private run directory.
 * Rets: 0 for a valid owner-only approval, -1 otherwise.
 */
int host_upload_policy_read(host_upload_policy *policy, int directory)
{
    size_t n;
    struct stat st;
    char *text = pkg_read_file(directory, "upload.sha256", 65, &n, &st);
    int bad = !text || n != 65 || text[64] != '\n' ||
              st.st_uid != geteuid() || (st.st_mode & 07777) != 0600 ||
              decode(text, policy->digest, sizeof(policy->digest)) ||
              pkg_stage_parent_disjoint(directory);
    free(text);
    policy->directory = bad ? -1 : directory;
    return bad ? -1 : 0;
}

/* Purpose: Check the fixed staging leaf identity before removing it.
 * Args: upload owns its recorded stage. Rets: 0 on success, -1 otherwise.
 */
static int remove_stage(const host_upload *upload)
{
    struct stat st;
    if (fstatat(upload->parent, STAGE, &st, AT_SYMLINK_NOFOLLOW))
        return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        upload->identity.st_dev != st.st_dev ||
        upload->identity.st_ino != st.st_ino)
        return -1;
    return unlinkat(upload->parent, STAGE, AT_REMOVEDIR);
}

/* Purpose: Remove staged files, then their empty parents, then the stage.
 * Args: slot owns a transfer or NULL. Rets: 0 on success, -1 on cleanup error.
 */
int host_upload_clear(host_upload **slot)
{
    host_upload *upload = *slot;
    *slot = NULL;
    if (!upload)
        return 0;
    int bad = upload->file >= 0 && close(upload->file) != 0;
    if (upload->dir >= 0) {
        for (size_t i = 0; i < upload->count; ++i)
            bad |= unlink_recorded(upload->dir, upload->files[i].path, 0) != 0;
        for (size_t i = 0; i < upload->count; ++i) {
            char *path = upload->files[i].path;
            for (char *slash; (slash = strrchr(path, '/')) != NULL;) {
                *slash = 0;
                /* A sibling can keep a shared directory nonempty for now. */
                (void)unlink_recorded(upload->dir, path, 1);
            }
        }
    }
    if (upload->have_identity)
        bad |= remove_stage(upload) != 0;
    if (upload->pin >= 0)
        bad |= close(upload->pin) != 0;
    if (upload->dir >= 0)
        bad |= close(upload->dir) != 0;
    EVP_MD_CTX_free(upload->hash);
    free(upload);
    return bad ? -1 : 0;
}

/* Purpose: Return the absolute upload deadline for the coordinator.
 * Args: upload is borrowed or NULL. Rets: Monotonic ms, or 0 if inactive.
 */
int64_t host_upload_deadline(const host_upload *upload)
{
    return upload ? upload->due : 0;
}

/* Purpose: Read one bounded, canonical nonnegative integer.
 * Args: value is borrowed; out receives a byte or file count.
 * Rets: 0 on success, -1 otherwise.
 */
static int number(const pj_value *value, size_t *out)
{
    if (!value || value->type != PJ_NUMBER || strlen(value->text) > 7)
        return -1;
    size_t n = 0;
    for (const char *p = value->text; *p; ++p) {
        if (*p < '0' || *p > '9')
            return -1;
        n = n * 10 + (size_t)(*p - '0');
    }
    *out = n;
    return 0;
}

/* Purpose: Validate an ordered, unique, bounded inventory before writes.
 * Args: upload receives files; list is the borrowed JSON array.
 * Rets: 0 on success, -1 otherwise.
 */
static int inventory(host_upload *upload, const pj_value *list)
{
    if (!list || list->type != PJ_ARRAY)
        return -1;
    size_t total = 0;
    int manifest = 0;
    for (const pj_value *row = list->child; row; row = row->next) {
        const char *const fields[] = {"path", "size"};
        const pj_value *path = pj_get(row, fields[0]);
        size_t size;
        if (upload->count == FILE_LIMIT || !pj_fields(row, fields, 2) ||
            !path || path->type != PJ_STRING || !pkg_path_valid(path->text) ||
            strlen(path->text) > PATH_LIMIT ||
            number(pj_get(row, fields[1]), &size) || !size ||
            size > BYTE_LIMIT - total)
            return -1;
        size_t depth = 1;
        for (const char *p = path->text; *p; ++p)
            depth += (*p == '/');
        if (depth > 4 || (upload->count &&
            strcmp(upload->files[upload->count - 1].path, path->text) >= 0))
            return -1;
        for (size_t i = 0; i < upload->count; ++i) {
            const char *prior = upload->files[i].path;
            size_t n = strlen(prior);
            if (!strncmp(path->text, prior, n) && path->text[n] == '/')
                return -1;
        }
        upload_file *file = &upload->files[upload->count++];
        memcpy(file->path, path->text, strlen(path->text) + 1);
        file->size = size;
        total += size;
        manifest |= !strcmp(path->text, "pkg.json");
    }
    return manifest ? 0 : -1;
}

/* Purpose: Create a private stage and fresh digest state.
 * Args: upload owns validated inventory and borrows the run directory.
 * Rets: 0 on success, -1 otherwise; caller discards partial state.
 */
static int stage_start(host_upload *upload)
{
    struct timespec ts;
    unsigned char random[16];
    if (clock_gettime(CLOCK_MONOTONIC, &ts) ||
        getrandom(random, sizeof(random), GRND_NONBLOCK) != sizeof(random))
        return -1;
    upload->due = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 +
                  HOST_UPLOAD_TTL_MS;
    for (size_t i = 0; i < sizeof(random); ++i)
        snprintf(upload->id + 2 * i, 3, "%02x", (unsigned int)random[i]);
    upload->hash = EVP_MD_CTX_new();
    if (!upload->hash ||
        EVP_DigestInit_ex(upload->hash, EVP_sha256(), NULL) != 1)
        return -1;
    int spare = fcntl(upload->parent, F_DUPFD_CLOEXEC, 0);
    if (spare < 0 || close(spare) ||
        pkg_stage_parent_disjoint(upload->parent) ||
        mkdirat(upload->parent, STAGE, 0700))
        return -1;
    /* Keep an independent observation for rollback if pinning fails. */
    struct stat named;
    int named_error = fstatat(upload->parent, STAGE, &named,
                             AT_SYMLINK_NOFOLLOW);
    if (!named_error) {
        if (!S_ISDIR(named.st_mode) || named.st_uid != geteuid())
            return -1;
        upload->identity = named;
        upload->have_identity = 1;
    }
    upload->pin = openat(upload->parent, STAGE,
                         O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat pinned;
    if (upload->pin < 0 || fstat(upload->pin, &pinned))
        return -1;
    if (pinned.st_uid != geteuid() || (!named_error &&
        (named.st_dev != pinned.st_dev || named.st_ino != pinned.st_ino))) {
        upload->have_identity = 0;
        return -1;
    }
    upload->identity = pinned;
    upload->have_identity = 1;
    if (named_error ||
        fchmodat(upload->parent, STAGE, 0700, AT_SYMLINK_NOFOLLOW))
        return -1;
    upload->dir = pkg_child_dir(upload->parent, STAGE, 0, 1);
    if (upload->dir < 0)
        return -1;
    if (fstat(upload->dir, &pinned) ||
        upload->identity.st_dev != pinned.st_dev ||
        upload->identity.st_ino != pinned.st_ino) {
        close(upload->dir);
        upload->dir = -1;
        return -1;
    }
    return 0;
}

/* Purpose: Open the next declared file exclusively and hash its header.
 * Args: upload owns the stage and active stream. Rets: 0 or -1.
 */
static int file_start(host_upload *upload)
{
    upload_file *file = &upload->files[upload->index];
    char *leaf;
    int parent = pkg_parent_open(upload->dir, file->path, 1, &leaf);
    if (parent < 0)
        return -1;
    upload->file = openat(parent, leaf, O_WRONLY | O_CREAT | O_EXCL |
                          O_NOFOLLOW | O_CLOEXEC, 0600);
    free(leaf);
    if (close(parent) || upload->file < 0 || fchmod(upload->file, 0600))
        return -1;
    char header[PATH_LIMIT + 16];
    int n = snprintf(header, sizeof(header), "%s\n%zu\n", file->path,
                     file->size);
    return n <= 0 || (size_t)n >= sizeof(header) ||
           EVP_DigestUpdate(upload->hash, header, (size_t)n) != 1 ? -1 : 0;
}

/* Purpose: Append bytes sequentially; close a completed file.
 * Args: upload owns the file state; data and size specify decoded bytes.
 * Rets: 0 on success, -1 if the transfer must be discarded.
 */
static int file_append(host_upload *upload, const unsigned char *data,
                       size_t size)
{
    if (upload->offset == 0 && file_start(upload))
        return -1;
    for (size_t sent = 0; sent < size;) {
        ssize_t n = write(upload->file, data + sent, size - sent);
        if (n <= 0)
            return -1;
        sent += (size_t)n;
    }
    if (EVP_DigestUpdate(upload->hash, data, size) != 1)
        return -1;
    upload->offset += size;
    if (upload->offset == upload->files[upload->index].size) {
        int closed = close(upload->file);
        upload->file = -1;
        upload->offset = 0;
        ++upload->index;
        if (closed)
            return -1;
    }
    return 0;
}

/* Purpose: Validate chunk shape, exact offset, file ID and remaining size.
 * Args: slot is a live upload; args are borrowed validated-object data.
 * Rets: Tool status. Invalid or repeated offsets do not modify state.
 */
static const char *chunk(host_upload **slot, const pj_value *args)
{
    host_upload *upload = *slot;
    size_t index, offset;
    const pj_value *data = pj_get(args, "data");
    if (!data || data->type != PJ_STRING ||
        number(pj_get(args, "file_id"), &index) ||
        number(pj_get(args, "offset"), &offset))
        return "invalid_request";
    if (upload->finished || index != upload->index ||
        index >= upload->count || offset != upload->offset)
        return "wrong_offset";
    size_t n = strlen(data->text);
    unsigned char bytes[CHUNK_LIMIT];
    if (!n || n % 2 || n / 2 > sizeof(bytes) ||
        n / 2 > upload->files[index].size - offset ||
        decode(data->text, bytes, n / 2))
        return "invalid_request";
    if (file_append(upload, bytes, n / 2)) {
        host_upload_clear(slot);
        return "io_error";
    }
    return "ok";
}

/* Purpose: Give an owned staged command wrapper its fixed executable mode.
 * Args: bin borrows the private bin directory; name is a validated leaf.
 * Rets: 0 on success, -1 on error.
 */
static int wrapper_mode(int bin, const char *name)
{
    int fd = openat(bin, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat st;
    int bad = fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
              st.st_uid != geteuid() || fchmod(fd, 0700);
    return close(fd) || bad ? -1 : 0;
}

/* Purpose: Derive wrapper modes from the approved native manifest only.
 * Args: upload borrows the complete stage with a verified digest.
 * Rets: Valid manifest, invalid data, or operational failure.
 */
static pkg_record_status apply_wrapper_modes(const host_upload *upload)
{
    size_t n;
    struct stat st;
    pkg_fs_status read_status;
    char *text = pkg_read_file_checked(upload->dir, "pkg.json", 65536, &n,
                                       &st, &read_status, NULL);
    if (!text)
        return read_status == PKG_FS_FAILED ? PKG_RECORD_FAILED :
                                              PKG_RECORD_INVALID;
    pj_value *manifest = pj_parse(text, n);
    int oom = !manifest && errno == ENOMEM;
    free(text);
    pkg_record_status status = oom ? PKG_RECORD_FAILED : PKG_RECORD_INVALID;
    int bin = -1;
    if (pkg_manifest_valid(manifest) &&
        strcmp(pj_get(manifest, "schema_version")->text, "1")) {
        status = PKG_RECORD_OK;
        const pj_value *files = pj_get(manifest, "files");
        const pj_value *commands = pj_get(manifest, "commands");
        for (size_t i = 0; i < upload->count; ++i) {
            const char *path = upload->files[i].path;
            if (strncmp(path, "bin/", 4) || !pkg_array_has(files, path) ||
                !pkg_array_has(commands, path + 4))
                continue;
            if (bin < 0)
                bin = pkg_child_dir(upload->dir, "bin", 0, 1);
            if (bin < 0 || wrapper_mode(bin, path + 4)) {
                status = PKG_RECORD_FAILED;
                break;
            }
        }
    }
    if (bin >= 0 && close(bin))
        status = PKG_RECORD_FAILED;
    pj_free(manifest);
    return status;
}

/* Purpose: Verify the exact approved digest and shared native data schema.
 * Args: policy supplies local approval; slot owns the active upload.
 * Rets: Tool status. A rejected completed upload is discarded.
 */
static const char *finish(const host_upload_policy *policy, host_upload **slot)
{
    host_upload *upload = *slot;
    if (upload->finished)
        return "already_finished";
    if (upload->index != upload->count)
        return "incomplete";
    unsigned char sum[32];
    unsigned int size;
    const char *status = "ok";
    if (EVP_DigestFinal_ex(upload->hash, sum, &size) != 1 ||
        size != sizeof(sum))
        status = "io_error";
    else if (memcmp(sum, policy->digest, sizeof(sum)))
        status = "digest_mismatch";
    else {
        pkg_record record = {0};
        pkg_record_status checked = apply_wrapper_modes(upload);
        if (checked == PKG_RECORD_OK)
            checked = pkg_native_record(upload->dir, &record, 1, NULL);
        record_free(&record);
        if (checked != PKG_RECORD_OK)
            status = checked == PKG_RECORD_INVALID ? "invalid_bundle" :
                                                     "io_error";
    }
    if (strcmp(status, "ok"))
        host_upload_clear(slot);
    else
        upload->finished = 1;
    return status;
}

/* Purpose: Run one upload request in the quiescent host coordinator.
 * Args: policy is locally approved; slot owns peer staging; args are borrowed.
 * Rets: Structured result without paths, bytes, secrets or implicit activation.
 */
host_upload_result host_upload_call(const host_upload_policy *policy,
                                    host_upload **slot, size_t operation,
                                    const pj_value *args)
{
    host_upload_result result = {.status = "invalid_request"};
    if (operation == UPLOAD_BEGIN) {
        const char *const fields[] = {"files"};
        if (!pj_fields(args, fields, 1))
            return result;
        if (*slot) {
            result.status = "busy";
            return result;
        }
        host_upload *upload = calloc(1, sizeof(*upload));
        if (!upload) {
            result.status = "io_error";
            return result;
        }
        upload->pin = upload->dir = upload->file = -1;
        upload->parent = policy->directory;
        if (inventory(upload, pj_get(args, fields[0]))) {
            free(upload);
            return result;
        }
        *slot = upload;
        if (stage_start(upload)) {
            host_upload_clear(slot);
            result.status = "io_error";
            return result;
        }
        memcpy(result.id, upload->id, sizeof(result.id));
        result.status = "ok";
        return result;
    }
    const char *const fields[] = {"upload_id", "file_id", "offset", "data"};
    size_t count = operation == UPLOAD_CHUNK ? 4 : 1;
    const pj_value *id = pj_get(args, fields[0]);
    if (!pj_fields(args, fields, count) || !id || id->type != PJ_STRING)
        return result;
    if (!*slot || strcmp(id->text, (*slot)->id)) {
        result.status = "unknown_upload";
        return result;
    }
    if (operation == UPLOAD_CHUNK)
        result.status = chunk(slot, args);
    else if (operation == UPLOAD_FINISH)
        result.status = finish(policy, slot);
    else if (operation == UPLOAD_ABORT)
        result.status = host_upload_clear(slot) ? "io_error" : "ok";
    else if (!(*slot)->finished)
        result.status = "incomplete";
    else {
        pkg_owned_install_result installed =
            host_pkg_install_owned_fd((*slot)->dir);
        pkg_native_install_status status = installed.status;
        result.release = installed.release;
        int cleanup = host_upload_clear(slot);
        result.committed = status != PKG_NATIVE_REJECTED;
        result.status = !result.committed ?
            (installed.restart_required ? "restart_required" : "rejected") :
            status == PKG_NATIVE_PUBLISHED_WITH_ERROR || cleanup ?
            "committed_with_error" : "ok";
    }
    return result;
}
