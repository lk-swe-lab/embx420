#ifndef PKG_FS_H
#define PKG_FS_H
#include <stddef.h>   /* size_t. */
#include <stdint.h>   /* uintmax_t. */
#include <sys/stat.h> /* struct stat. */
#include <sys/types.h> /* mode_t. */

typedef struct {
    int root;
    int lock;
    char *path;
} pkg_root;

typedef enum {
    PKG_FS_OK,
    PKG_FS_ABSENT,
    PKG_FS_INVALID,
    PKG_FS_FAILED
} pkg_fs_status;

/* One call's remaining work. NULL budget denotes the legacy unbounded path. */
typedef struct {
    size_t rows, root_entries, nested_entries, bytes, read_retries;
    int limited;
} pkg_scan_budget;

int pkg_scan_take(pkg_scan_budget *budget, size_t *left, uintmax_t amount);
int pkg_dir_open(const char *path);
int pkg_dirs_disjoint(int first, int second);
int pkg_install_disjoint(int source);
int pkg_stage_parent_disjoint(int parent);
int pkg_child_dir(int parent, const char *name, int create, int managed);
int pkg_child_dir_checked(int parent, const char *name, int create, int managed,
                          pkg_fs_status *status);
int pkg_root_open(pkg_root *root, int create);
int pkg_root_open_existing(pkg_root *root);
int pkg_root_close(pkg_root *root);
char *pkg_read_file(int dir, const char *path, size_t limit, size_t *length,
                    struct stat *info);
char *pkg_read_file_checked(int dir, const char *path, size_t limit,
                            size_t *length, struct stat *info,
                            pkg_fs_status *status, pkg_scan_budget *budget);
int pkg_parent_open(int dir, const char *path, int create, char **leaf);
int pkg_same_file(const struct stat *a, const struct stat *b);
int pkg_write_file(int dir, const char *path, const char *data, size_t length,
                   mode_t mode);
#endif
