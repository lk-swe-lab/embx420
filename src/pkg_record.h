#ifndef PKG_RECORD_H
#define PKG_RECORD_H
#include "pkg_store.h" /* pkg_record. */
#include "pkg_fs.h"    /* pkg_scan_budget. */
/* Internal validated-record primitives; caller owns records/descriptors. */
void record_free(pkg_record *record);
typedef enum {
    PKG_RECORD_OK = 0,
    PKG_RECORD_INVALID = -1,
    PKG_RECORD_FAILED = -2
} pkg_record_status;
pkg_record_status record_read(int fd, pkg_record *record, int relaxed,
                              int managed);
pkg_record_status record_read_budget(int fd, pkg_record *record, int relaxed,
                                     int managed, pkg_scan_budget *budget);
int stage_copy(int source, int stage, const pkg_record *record);
int payload_delete(int fd, const pkg_record *record);
int unlink_recorded(int fd, const char *path, int directory);
#endif
