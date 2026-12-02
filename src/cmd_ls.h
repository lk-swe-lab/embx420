#ifndef CMD_LS_H
#define CMD_LS_H
#include "cmd_spec.h" /* cmd_spec_t. */
#include <dirent.h>   /* DIR. */
#include <stdbool.h>  /* bool. */
#include <stddef.h>   /* size_t. */
#include <stdint.h>   /* intmax_t, uint32_t. */
#include <sys/stat.h> /* struct stat. */

struct ls_entry {
    char *name;
    struct stat info;
};

struct ls_listing {
    struct ls_entry *entries;
    size_t count;
};

struct ls_row {
    const char *name;
    const char *type;
    intmax_t size;
    intmax_t mtime;
};

/* Read from the current position of dir. Do not rewind or close it.
 * If all is false, omit names that start with '.'. Count each entry read,
 * including filtered entries and dot entries, against max_examined.
 * NULL means no limit. Read at most one extra entry to detect excess.
 * Start with a zero-initialized out. On success (0), out owns byte-sorted
 * names (raw bytes) and metadata (do not follow final symlinks).
 * On failure (-1), out stays empty. errno is E2BIG for excess, or the
 * underlying read, lookup, or allocation error.
 */
int ls_collect_dir(DIR *dir, bool all, const size_t *max_examined,
                   struct ls_listing *out);

/* Free the owned rows and reset the listing to empty. */
void ls_listing_free(struct ls_listing *list);

/* Borrow the JSON field values, or fail with EILSEQ for an invalid name. */
int ls_entry_row(const struct ls_entry *entry, struct ls_row *row);

#define AISHELL_LIST_FILES_ENTRY "aishell_list_files_entry_v1"
#define AISHELL_LIST_FILES_V1 1u

/* Optional native export. The provider owns the immutable descriptor and
 * frees its listings. The host borrows the command and provides the cursor. */
typedef struct {
    uint32_t size;
    uint32_t version;
    const cmd_spec_t *command;
    int (*collect)(DIR *, bool, const size_t *, struct ls_listing *);
    void (*release)(struct ls_listing *);
    int (*row)(const struct ls_entry *, struct ls_row *);
} aishell_list_files_v1;

typedef const aishell_list_files_v1 *(*aishell_list_files_entry_fn)(void);

extern cmd_spec_t cmd_ls_spec;
#endif
