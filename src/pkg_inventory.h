#ifndef PKG_INVENTORY_H
#define PKG_INVENTORY_H
#include "pkg_list.h"   /* pkg_list_row. */
#include "pkg_record.h" /* pkg_record. */

int pkg_native_version_valid(const char *value);
pkg_record_status pkg_native_record(int fd, pkg_record *record, int managed,
                                    FILE *errors);
typedef enum {
    PKG_SELECTION_PRESENT = 0,
    PKG_SELECTION_ABSENT = 1,
    PKG_SELECTION_INVALID = -1,
    PKG_SELECTION_FAILED = -2
} pkg_selection_read_status;
pkg_selection_read_status pkg_selection_read(int active, const char *name,
                                        char **output);

typedef int (*pkg_inventory_sink)(const pkg_list_row *, const pkg_record *,
                                  void *);
int pkg_inventory_walk(const char *name, pkg_inventory_sink sink, void *context,
                       FILE *errors);
/* Native bounded operation; not a module ABI callback. */
int pkg_list_run_bounded(pkg_list_request request, pkg_list_sink sink,
                         void *context);
int pkg_inventory_walk_budget(const char *name, pkg_inventory_sink sink,
                              void *context, FILE *errors,
                              pkg_scan_budget *budget);
#endif
