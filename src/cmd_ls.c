#define _XOPEN_SOURCE 700
#include "cmd_ls.h"       /* cmd_spec_t, ls_entry, ls_listing, ls_row. */
#include "cmd_metadata.h" /* cmd_help_export. */
#include "cmd_lines.h"    /* lines_write, lines_utf8, lines_quote. */
#include <argtable3.h>    /* Argument definitions, parsing, help, cleanup. */
#include <dirent.h>       /* DIR, opendir, readdir, dirfd, closedir. */
#include <errno.h>        /* errno, E2BIG, EIO, ENOMEM, EILSEQ. */
#include <fcntl.h>        /* AT_SYMLINK_NOFOLLOW. */
#include <inttypes.h>     /* intmax_t, uintmax_t, PRIdMAX, PRIuMAX. */
#include <stdint.h>       /* SIZE_MAX. */
#include <stdio.h>    /* fputs, fprintf, snprintf, fflush, ferror, clearerr. */
#include <stdlib.h>   /* malloc, realloc, free, qsort. */
#include <string.h>   /* memcpy, strcmp, strlen, strdup, strerror. */
#include <sys/stat.h> /* lstat, fstatat, struct stat, mode_t, S_IS* macros. */

enum { HELP, ALL, LONG, SINGLE, JSON, FILE_ARG, END, ARG_COUNT };

/* Purpose: Define the parser and help in one invocation-local table.
 * Args: table receives owned definitions.
 * Rets: Nonzero on allocation failure.
 */
static int arguments_build(void **table)
{
    table[HELP] = arg_lit0("h", "help", "Show help and exit.");
    table[ALL] = arg_lit0("a", "all", "Include hidden and dot entries.");
    table[LONG] = arg_lit0("l", NULL, "Permissions, uid, gid, bytes, mtime.");
    table[SINGLE] = arg_lit0("1", NULL, "One raw name per line (default).");
    table[JSON] = arg_lit0(NULL, "json", "Emit a UTF-8 JSON entry array.");
    table[FILE_ARG] =
        arg_filen(NULL, NULL, "FILE", 0, 1, "Directory or file; default '.'.");
    table[END] = arg_end(20);
    return arg_nullcheck(table);
}

/* Purpose: Print parser-derived help.
 * Args: out is a borrowed stream; table holds definitions.
 * Rets: void.
 */
static void help_print(FILE *out, void **table)
{
    fputs("Usage: ls", out);
    arg_print_syntax(out, table, "\n\n");
    arg_print_glossary(out, table, "  %-20s %s\n");
    fputs("\nList entries in byte order without following symlinks.\n"
          "Exit status: 0 success, 1 operational failure, 2 argument error.\n",
          out);
}

/* Purpose: Release all invocation-owned listing memory.
 * Args: list holds owned names and entry storage.
 * Rets: void.
 */
void ls_listing_free(struct ls_listing *list)
{
    for (size_t i = 0; i < list->count; ++i)
        free(list->entries[i].name);
    free(list->entries);
    *list = (struct ls_listing){0};
}

/* Purpose: Append a copied name with checked dynamic storage growth.
 * Args: list owns storage; capacity counts its slots; name and info are data.
 * Rets: Zero on success, -1 with errno on failure.
 */
static int listing_add(struct ls_listing *list, size_t *capacity,
                       const char *name, const struct stat *info)
{
    if (list->count == *capacity) {
        size_t slots = *capacity == 0 ? 16 : *capacity * 2;
        if (slots < *capacity || slots > SIZE_MAX / sizeof(*list->entries)) {
            errno = ENOMEM;
            return -1;
        }
        struct ls_entry *next =
            realloc(list->entries, slots * sizeof(*list->entries));
        if (next == NULL)
            return -1;
        list->entries = next;
        *capacity = slots;
    }
    char *copy = strdup(name);
    if (copy == NULL)
        return -1;
    list->entries[list->count].name = copy;
    list->entries[list->count++].info = *info;
    return 0;
}

/* Purpose: Compare names using unsigned-byte lexical order.
 * Args: left and right point to entries.
 * Rets: Negative, zero, positive according to name ordering.
 */
static int entry_compare(const void *left, const void *right)
{
    const struct ls_entry *a = left;
    const struct ls_entry *b = right;
    return strcmp(a->name, b->name);
}

/* Purpose: Collect and sort typed rows before publishing the result.
 * Args: dir is borrowed; all enables hidden names; max_examined is an
 *       optional scan limit; out receives ownership on success.
 * Rets: Zero on success, -1 with errno on failure.
 * Notes: Directory access may update atime; never read file contents.
 */
int ls_collect_dir(DIR *dir, bool all, const size_t *max_examined,
                   struct ls_listing *out)
{
    struct ls_listing list = {0};
    size_t capacity = 0;
    size_t remaining = max_examined == NULL ? 0 : *max_examined;
    int error;
    for (;;) {
        errno = 0;
        struct dirent *item = readdir(dir);
        if (item == NULL) {
            if (errno != 0)
                goto failure;
            break;
        }
        if (max_examined != NULL) {
            if (remaining == 0) {
                errno = E2BIG;
                goto failure;
            }
            --remaining;
        }
        if (!all && item->d_name[0] == '.')
            continue;
        struct stat info;
        if (fstatat(dirfd(dir), item->d_name, &info, AT_SYMLINK_NOFOLLOW) !=
                0 ||
            listing_add(&list, &capacity, item->d_name, &info) != 0)
            goto failure;
    }
    if (list.count > 1)
        qsort(list.entries, list.count, sizeof(*list.entries), entry_compare);
    *out = list;
    return 0;

failure:
    error = errno;
    ls_listing_free(&list);
    errno = error;
    return -1;
}

/* Purpose: Gather one CLI operand before any output.
 * Args: path is borrowed; list receives results; all enables hidden names.
 * Rets: Zero on success, -1 with errno on failure.
 */
static int listing_read(const char *path, struct ls_listing *list, bool all)
{
    struct stat info;
    if (lstat(path, &info) != 0)
        return -1;
    if (!S_ISDIR(info.st_mode)) {
        size_t capacity = 0;
        return listing_add(list, &capacity, path, &info);
    }
    DIR *dir = opendir(path);
    if (dir == NULL)
        return -1;
    int result = ls_collect_dir(dir, all, NULL, list);
    int error = errno;
    if (closedir(dir) != 0 && result == 0) {
        error = errno;
        result = -1;
    }
    errno = error;
    return result;
}

/* Purpose: Identify the type character in a permissions row.
 * Args: mode contains the file type and permission bits.
 * Rets: The POSIX file-type character or '?' for unknown types.
 */
static char type_character(mode_t mode)
{
    if (S_ISREG(mode))
        return '-';
    if (S_ISDIR(mode))
        return 'd';
    if (S_ISLNK(mode))
        return 'l';
    if (S_ISFIFO(mode))
        return 'p';
    if (S_ISSOCK(mode))
        return 's';
    if (S_ISCHR(mode))
        return 'c';
    if (S_ISBLK(mode))
        return 'b';
    return '?';
}

/* Purpose: Format permissions including special execute-bit semantics.
 * Args: mode is metadata; out receives ten characters and a terminator.
 * Rets: void.
 */
static void permissions(mode_t mode, char out[11])
{
    const mode_t bits[] = {S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP,
                           S_IXGRP, S_IROTH, S_IWOTH, S_IXOTH};
    const char chars[] = "rwxrwxrwx";
    out[0] = type_character(mode);
    for (size_t i = 0; i < 9; ++i)
        out[i + 1] = (mode & bits[i]) != 0 ? chars[i] : '-';
    if ((mode & S_ISUID) != 0)
        out[3] = (mode & S_IXUSR) != 0 ? 's' : 'S';
    if ((mode & S_ISGID) != 0)
        out[6] = (mode & S_IXGRP) != 0 ? 's' : 'S';
    if ((mode & S_ISVTX) != 0)
        out[9] = (mode & S_IXOTH) != 0 ? 't' : 'T';
    out[10] = '\0';
}

/* Purpose: Emit the stable numeric metadata prefix for a long row.
 * Args: info contains metadata obtained without following the final link.
 * Rets: Zero on success, -1 with errno on failure.
 */
static int metadata_print(const struct stat *info)
{
    char mode[11];
    char buffer[256];
    permissions(info->st_mode, mode);
    int count =
        snprintf(buffer, sizeof(buffer),
                 "%s\t%" PRIuMAX "\t%" PRIuMAX "\t%" PRIdMAX "\t%" PRIdMAX "\t",
                 mode, (uintmax_t)info->st_uid, (uintmax_t)info->st_gid,
                 (intmax_t)info->st_size, (intmax_t)info->st_mtime);
    if (count < 0 || (size_t)count >= sizeof(buffer)) {
        errno = EIO;
        return -1;
    }
    return lines_write((const unsigned char *)buffer, (size_t)count);
}

/* Purpose: Describe the file type using stable JSON labels.
 * Args: mode contains the file type bits.
 * Rets: Borrowed constant string.
 */
static const char *type_name(mode_t mode)
{
    switch (type_character(mode)) {
    case '-':
        return "regular";
    case 'd':
        return "directory";
    case 'l':
        return "symlink";
    case 'p':
        return "fifo";
    case 's':
        return "socket";
    case 'c':
        return "character";
    case 'b':
        return "block";
    default:
        return "unknown";
    }
}

/* Purpose: Supply the shared typed JSON fields for an entry.
 * Args: entry owns the metadata and name.
 * Rets: JSON fields, borrowing the name.
 */
static struct ls_row entry_fields(const struct ls_entry *entry)
{
    return (struct ls_row){entry->name, type_name(entry->info.st_mode),
                           (intmax_t)entry->info.st_size,
                           (intmax_t)entry->info.st_mtime};
}

/* Purpose: Supply JSON fields with a validated name.
 * Args: entry owns metadata and name; row receives borrowed fields.
 * Rets: Zero on success, -1 with EILSEQ on invalid UTF-8.
 */
int ls_entry_row(const struct ls_entry *entry, struct ls_row *row)
{
    if (!lines_utf8((const unsigned char *)entry->name,
                    strlen(entry->name))) {
        errno = EILSEQ;
        return -1;
    }
    *row = entry_fields(entry);
    return 0;
}

/* Purpose: Emit JSON only after validating every selected name.
 * Args: list holds sorted entries with metadata.
 * Rets: Zero on success, -1 with errno on encoding or output failure.
 * Notes: Output errors may leave a partial array; lookup errors cannot.
 */
static int listing_json(const struct ls_listing *list)
{
    for (size_t i = 0; i < list->count; ++i) {
        struct ls_row row;
        if (ls_entry_row(&list->entries[i], &row) != 0)
            return -1;
    }
    if (lines_write((const unsigned char *)"[", 1) != 0)
        return -1;
    for (size_t i = 0; i < list->count; ++i) {
        struct ls_row row = entry_fields(&list->entries[i]);
        const char *prefix = i == 0 ? "{\"name\":" : ",{\"name\":";
        if (lines_write((const unsigned char *)prefix, strlen(prefix)) != 0 ||
            lines_quote((const unsigned char *)row.name,
                        strlen(row.name)) != 0)
            return -1;
        char buffer[256];
        int count = snprintf(
            buffer, sizeof(buffer),
            ",\"type\":\"%s\",\"size\":%" PRIdMAX ",\"mtime\":%" PRIdMAX "}",
            row.type, row.size, row.mtime);
        if (count < 0 || (size_t)count >= sizeof(buffer)) {
            errno = EIO;
            return -1;
        }
        if (lines_write((const unsigned char *)buffer, (size_t)count) != 0)
            return -1;
    }
    return lines_write((const unsigned char *)"]\n", 2);
}

/* Purpose: Write raw names followed by LF.
 * Args: list holds sorted entries; long_format and json select formatting.
 * Rets: Zero on success, -1 with errno on failure.
 */
static int listing_print(const struct ls_listing *list, int long_format,
                         int json)
{
    if (json)
        return listing_json(list);
    for (size_t i = 0; i < list->count; ++i) {
        const char *name = list->entries[i].name;
        if (long_format && metadata_print(&list->entries[i].info) != 0)
            return -1;
        if (lines_write((const unsigned char *)name, strlen(name)) != 0 ||
            lines_write((const unsigned char *)"\n", 1) != 0)
            return -1;
    }
    return 0;
}

/* Purpose: Parse and execute a listing using invocation-local resources.
 * Args: argc and argv describe borrowed arguments.
 * Rets: 0 success, 1 operational failure, 2 argument error.
 * Notes: Preserve argv, cwd, borrowed descriptors, and signal dispositions.
 */
static int ls_run(int argc, char **argv)
{
    if (argc < 1 || argv == NULL) {
        fputs("ls: invalid module arguments\n", stderr);
        return 2;
    }
    for (int i = 0; i < argc; ++i) {
        if (argv[i] == NULL) {
            fputs("ls: invalid module arguments\n", stderr);
            return 2;
        }
    }
    int export_status = cmd_help_export(&cmd_ls_spec, argc, argv);
    if (export_status >= 0)
        return export_status;
    void *table[ARG_COUNT] = {0};
    struct ls_listing list = {0};
    char **copy = NULL;
    int status = 1;
    if (arguments_build(table) != 0)
        goto failure;
    copy = malloc(((size_t)argc + 1) * sizeof(*copy));
    if (copy == NULL)
        goto failure;
    memcpy(copy, argv, (size_t)argc * sizeof(*copy));
    copy[argc] = NULL;
    if (arg_parse(argc, copy, table) != 0) {
        arg_print_errors(stderr, table[END], "ls");
        status = 2;
        goto done;
    }
    if (((struct arg_lit *)table[HELP])->count != 0) {
        help_print(stdout, table);
        if (fflush(stdout) != 0 || ferror(stdout)) {
            int error = errno == 0 ? EIO : errno;
            clearerr(stdout);
            errno = error;
            goto failure;
        }
    } else {
        struct arg_file *file = table[FILE_ARG];
        const char *path = file->count == 0 ? "." : file->filename[0];
        bool all = ((struct arg_lit *)table[ALL])->count != 0;
        if (listing_read(path, &list, all) != 0)
            goto failure;
        if (listing_print(&list, ((struct arg_lit *)table[LONG])->count,
                          ((struct arg_lit *)table[JSON])->count) != 0)
            goto failure;
    }
    status = 0;
    goto done;
failure:
    fprintf(stderr, "ls: %s\n", strerror(errno));
done:
    ls_listing_free(&list);
    free(copy);
    arg_freetable(table, ARG_COUNT);
    return status;
}

/* Purpose: Expose help to a caller-selected stream.
 * Args: out is borrowed.
 * Rets: void; stream error state indicates failure.
 */
static void ls_usage(FILE *out)
{
    void *table[ARG_COUNT] = {0};
    if (arguments_build(table) == 0)
        help_print(out, table);
    arg_freetable(table, ARG_COUNT);
}

/* Purpose: Expose the logical argument table to documentation exporters.
 * Args: visit borrows the table; context is passed unchanged.
 * Rets: 0 on success, -1 on failure.
 */
static int ls_metadata(cmd_metadata_visitor visit, void *context)
{
    if (visit == NULL)
        return -1;
    void *table[ARG_COUNT] = {0};
    int result = arguments_build(table) == 0 && visit(table, context) == 0;
    arg_freetable(table, ARG_COUNT);
    return result ? 0 : -1;
}

cmd_spec_t cmd_ls_spec = {"ls",
                          "List directory contents.",
                          "List one directory or file in byte order.",
                          ls_run,
                          ls_usage,
                          ls_metadata};
