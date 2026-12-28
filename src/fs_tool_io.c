/* Summary: Read bounded regular-file bytes for typed command providers.
 * Purpose: Keep binary data and descriptor ownership explicit.
 */
#define _POSIX_C_SOURCE 200809L
#include "fs_tool_io.h" /* Bounded byte acquisition. */
#include <errno.h> /* errno and refusal codes. */
#include <sys/stat.h> /* fstat and regular-file tests. */
#include <unistd.h> /* pread. */

/* Purpose: Acquire one bounded, single-link regular-file snapshot.
 * Args: fd is borrowed; out receives bytes without changing fd position.
 * Rets: 0 success, -1 size, metadata, retry or read failure.
 * Notes: Kernel I/O itself has no hard wall-clock cancellation guarantee.
 */
int fs_tool_read(int fd, aishell_fs_result *out)
{
    struct stat info;
    if (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_size < 0 || info.st_size > AISHELL_FS_BYTES_MAX) {
        errno = E2BIG;
        return -1;
    }
    out->length = 0;
    unsigned int retries = 0;
    for (;;) {
        unsigned char extra;
        size_t left = AISHELL_FS_BYTES_MAX - out->length;
        ssize_t got = pread(fd, left ? out->data + out->length : &extra,
                            left ? left : 1, (off_t)out->length);
        if (got < 0) {
            if (errno == EINTR && ++retries <= 8)
                continue;
            return -1;
        }
        if (!got)
            break;
        if (!left) {
            errno = E2BIG;
            return -1;
        }
        out->length += (size_t)got;
    }
    struct stat after;
    if (fstat(fd, &after) || after.st_size != info.st_size ||
        after.st_nlink != 1 || after.st_mtime != info.st_mtime ||
        after.st_ctime != info.st_ctime ||
        after.st_mtim.tv_nsec != info.st_mtim.tv_nsec ||
        after.st_ctim.tv_nsec != info.st_ctim.tv_nsec) {
        errno = ESTALE;
        return -1;
    }
    return 0;
}
