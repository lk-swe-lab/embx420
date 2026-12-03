/* Summary: Validate native commands and publish selection files.
 * Purpose: Share the same rules and commit point with the package command.
 */
#define _GNU_SOURCE
#include "pkg_selection_core.h" /* Shared validation and selection API. */
#include "cmd_metadata.h"       /* cmd_metadata_write. */
#include "module_usage.h"       /* module_usage_write. */
#include "pkg_inventory.h"      /* pkg_selection_read. */
#include "pkg_schema.h"         /* pkg_text. */
#include <errno.h>              /* errno, EINTR. */
#include <fcntl.h>              /* openat, O_*. */
#include <stdlib.h>             /* free. */
#include <string.h>             /* strcmp, strlen. */
#include <sys/stat.h>           /* fchmod. */
#include <unistd.h>             /* close, write, fsync, getpid, unlinkat. */

/* Purpose: Atomically change one active selection without unsafe replacement.
 * Args: active borrows a locked private directory; name/version are valid;
 *       NULL version removes selection; sequence is caller-owned.
 * Rets: 0 committed, -1 no successful selection change.
 */
int pkg_selection_write(int active, const char *name, const char *version,
                        unsigned long *sequence)
{
    char *old = NULL;
    int state = pkg_selection_read(active, name, &old);
    free(old);
    if (state < 0)
        return -1;
    if (version == NULL)
        return state == 1 ? -1 : unlinkat(active, name, 0);
    char temporary[80];
    snprintf(temporary, sizeof(temporary), ".selection-%ld-%lu", (long)getpid(),
             (*sequence)++);
    int fd = openat(active, temporary,
                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    int status = 0;
    size_t used = 0, length = strlen(version);
    while (used < length) {
        ssize_t wrote = write(fd, version + used, length - used);
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0) {
            status = -1;
            break;
        }
        used += (size_t)wrote;
    }
    if (fchmod(fd, 0600) || fsync(fd))
        status = -1;
    if (close(fd))
        status = -1;
    if (!status)
        status = renameat(active, temporary, active, name);
    if (status != 0)
        unlinkat(active, temporary, 0);
    return status;
}

/* Purpose: Compare schema-valid JSON, normalizing member order and zero.
 * Args: a and b borrow bounded parsed trees.
 * Rets: Nonzero for equal values and ordered array elements.
 */
static int json_equal(const pj_value *a, const pj_value *b)
{
    if (a == NULL || b == NULL || a->type != b->type ||
        pj_count(a) != pj_count(b))
        return 0;
    if (a->text != NULL || b->text != NULL) {
        if (a->text == NULL || b->text == NULL)
            return 0;
        const char *left = a->text;
        const char *right = b->text;
        if (a->type == PJ_NUMBER) {
            if (!strcmp(left, "-0"))
                left = "0";
            if (!strcmp(right, "-0"))
                right = "0";
        }
        return !strcmp(left, right);
    }
    const pj_value *q = b->child;
    for (const pj_value *p = a->child; p; p = p->next) {
        if (a->type == PJ_OBJECT)
            q = pj_get(b, p->key);
        if (!json_equal(p, q))
            return 0;
        if (a->type != PJ_OBJECT)
            q = q->next;
    }
    return 1;
}

/* Purpose: Compare stored metadata to the command's authoritative exporter.
 * Args: spec and expected are borrowed; neither is changed or retained.
 * Rets: Nonzero for an exact decoded match, zero on drift or any failure.
 */
static int metadata_matches(const cmd_spec_t *spec, const pj_value *expected,
                            int usage_only)
{
    char *data = NULL;
    size_t length = 0;
    FILE *stream = open_memstream(&data, &length);
    if (stream == NULL)
        return 0;
    int status = usage_only ? module_usage_write(stream, spec)
                            : cmd_metadata_write(stream, spec);
    if (fclose(stream))
        status = -1;
    pj_value *actual = status ? NULL : pj_parse(data, length);
    int equal = json_equal(actual, expected);
    pj_free(actual);
    free(data);
    return equal;
}

/* Purpose: Validate each module against its manifest and stored metadata.
 * Args: host supplies inspection; directory/record are borrowed; out is new.
 * Rets: 0 valid, -2 inspection/metadata failure, -1 other rejection.
 */
int pkg_check_modules(const aishell_host_v1 *host, const char *directory,
                      const pkg_record *record, pkg_checked_modules *out)
{
    const pj_value *schema = pj_get(record->manifest, "schema_version");
    int usage_only = !strcmp(schema->text, "3");
    out->count = 0;
    for (const pj_value *p = pj_get(record->manifest, "commands")->child;
         p != NULL; p = p->next) {
        size_t i = out->count;
        if (i == PKG_COMMAND_LIMIT)
            return -1;
        int n = snprintf(out->storage[i], sizeof(out->storage[i]),
                         "%s/lib/%s.so", directory, p->text);
        if (n < 0 || (size_t)n >= sizeof(out->storage[i]))
            return -1;
        out->paths[i] = out->storage[i];
        const cmd_spec_t *spec =
            host->inspect_command(host->context, out->paths[i]);
        const pj_value *metadata = pj_get(record->metadata, "commands")->child;
        while (metadata && strcmp(pkg_text(metadata, "name"), p->text))
            metadata = metadata->next;
        if (spec == NULL || !metadata_matches(spec, metadata, usage_only))
            return -2;
        out->specs[i] = spec;
        out->names[i] = p->text;
        ++out->count;
    }
    return 0;
}
