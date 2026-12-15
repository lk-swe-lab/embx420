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

/* Acquire an owned startup copy. Reuse only a valid stamped installation. */
int pkg_native_acquire(int source, const pkg_record *record);

/* The explicit host prepares routes before detach, then commits at detach.
 * finish is called once, including refusal paths after successful prepare. */
typedef struct {
    int (*prepare)(const pkg_root *root, int release, const char *directory,
                   const char *name, const char *version, void **ticket);
    void (*finish)(void *ticket, int committed);
} pkg_native_remove_hooks;
typedef enum {
    PKG_REMOVE_OK,
    PKG_REMOVE_INVALID_REQUEST,
    PKG_REMOVE_NOT_FOUND,
    PKG_REMOVE_ACTIVE,
    PKG_REMOVE_REJECTED,
    PKG_REMOVE_IO_ERROR,
    PKG_REMOVE_COMMITTED_WITH_ERROR
} pkg_remove_status;
typedef struct {
    pkg_remove_status status;
    int committed;
    int cleanup_pending;
    int restart_required;
    char residue[80]; /* Private leaf only; do not send it to remote callers. */
    const char *diagnostic; /* Static local text, not a status discriminator. */
} pkg_remove_result;
typedef enum { PKG_REMOVE_INACTIVE, PKG_REMOVE_DEACTIVATE } pkg_remove_policy;

/* Typed truth from the transaction which observes detach and cleanup.
 * errors is optional. hooks, when supplied, run under the same store lock. */
pkg_remove_result pkg_native_uninstall(const char *name, const char *version,
                                       int (*protect)(int), FILE *errors,
                                       pkg_remove_policy policy,
                                       const pkg_native_remove_hooks *hooks);

/* Install a pinned, trusted native bundle with owned-copy evidence.
 * Does not load or select. Stamp only the staged installed copy. */
pkg_native_install_status pkg_native_install_owned_fd(
    int source, pkg_native_release *release, FILE *errors);
/* Internal host guard uses the same validated record which is published.
 * Refusal runs before root creation/staging and cannot invoke native code. */
pkg_native_install_status pkg_native_install_owned_guarded_fd(
    int source, pkg_native_release *release, FILE *errors,
    int (*retired)(const char *, const char *), int *restart_required);

int pkg_native_remove_live(const char *name, const char *version,
                           int (*protect)(int), FILE *errors,
                           const pkg_native_remove_hooks *hooks);

/* Remove one exact inactive CLI release. protect tests catalog sharing. */
int pkg_native_remove(const char *name, const char *version,
                      int (*protect)(int), FILE *errors);
#endif
