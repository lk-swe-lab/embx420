#ifndef PKG_NATIVE_H
#define PKG_NATIVE_H
#include "pkg_record.h" /* pkg_root, pkg_record, record_free, pkg_fs_status. */
#include <stdio.h>      /* FILE. */

typedef enum {
    PKG_RELEASE_FOUND,
    PKG_RELEASE_ABSENT,
    PKG_RELEASE_INVALID,
    PKG_RELEASE_FAILED
} pkg_release_status;

/* Borrow an open, locked root. Read exactly name/version without executing
 * code or consulting the catalog or .active. Supply an unowned record and a
 * 4096-byte path buffer. Only FOUND transfers record ownership and a path.
 * Other results leave the record and path empty. Errors can be NULL. */
pkg_release_status pkg_native_lookup(const pkg_root *root, const char *name,
                                     const char *version, pkg_record *record,
                                     char path[4096], FILE *errors);
typedef struct {
    char name[64];
    char version[24];
    char path[4096];
} pkg_native_release;

typedef enum {
    PKG_NATIVE_REJECTED,
    PKG_NATIVE_INSTALLED,
    PKG_NATIVE_PUBLISHED_WITH_ERROR
} pkg_native_install_status;

/* Publish a trusted local native bundle without loading or selecting it.
 * Only published results return an exact identity; rejection clears release.
 * PUBLISHED_WITH_ERROR means publication occurred but cleanup failed.
 * The source is borrowed and errors is an optional diagnostic stream. */
pkg_native_install_status pkg_native_install(const char *source,
                                             pkg_native_release *release,
                                             FILE *errors);

/* Install from a borrowed, pinned source directory. Never load or select. */
pkg_native_install_status pkg_native_install_fd(int source,
                                                pkg_native_release *release,
                                                FILE *errors);

/* Internal CLI seam: source open checks disjointness before root creation.
 * On success the caller owns the descriptor and record. On failure the
 * caller receives neither. The record output must not own an allocation. */
int pkg_native_source_open(const char *source, pkg_record *record,
                           FILE *errors);

typedef struct {
    int (*preflight)(const char *path, const char *root, const char *leaf,
                     const pkg_record *record, void *context);
    int (*select)(const pkg_record *record, void *context);
    void *context;
    unsigned long *sequence;
    int mark_owned;
} pkg_native_cli_hooks;

/* Internal publication step. Borrow the locked root, source and record.
 * Only the CLI passes hooks: preflight sees the staged copy; select runs
 * only after publication, still under the same lock. Neither owns inputs.
 * CLI staging and selection share the caller's temporary-name sequence.
 * Pass NULL for release when the caller does not need an absolute path.
 * Selection failure retains the release and returns PUBLISHED_WITH_ERROR. */
pkg_native_install_status pkg_native_publish(const pkg_root *root, int source,
                                             const pkg_record *record,
                                             const pkg_native_cli_hooks *cli,
                                             pkg_native_release *release);

/* Remove one exact inactive CLI release. protect tests catalog sharing. */
int pkg_native_remove(const char *name, const char *version,
                      int (*protect)(int), FILE *errors);
#endif
