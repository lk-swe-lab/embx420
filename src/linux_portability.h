/* Linux APIs absent from the pinned ARM uClibc 1.0.31 exports.
 * Keep ordinary libc calls visible to linker-wrap tests on other libcs.
 */
#ifndef AISHELL_LINUX_PORTABILITY_H
#define AISHELL_LINUX_PORTABILITY_H
#include <errno.h>       /* errno, ENOSYS. */
#include <fcntl.h>       /* O_DIRECTORY. */
#include <stddef.h>      /* size_t. */
#include <stdio.h>       /* renameat2 on glibc. */
#include <string.h>      /* explicit_bzero on glibc. */
#include <sys/uio.h>     /* struct iovec, pwritev2 on glibc. */

#ifdef __UCLIBC__
#include <linux/fs.h>    /* RENAME_NOREPLACE. */
#include <sys/syscall.h> /* SYS_renameat2, SYS_pwritev2. */
#include <unistd.h>      /* syscall. */

#ifndef O_TMPFILE
/* Verified SDK Linux asm-generic/fcntl.h: __O_TMPFILE | O_DIRECTORY.
 * Use libc's architecture-specific O_DIRECTORY (ARM differs from generic).
 */
#define O_TMPFILE (020000000 | O_DIRECTORY)
#endif

/* Purpose: Keep atomic no-replace publication without a libc wrapper.
 * Args: Same directory, path and flags arguments as Linux renameat2.
 * Rets: 0 on success, -1 with errno on refusal, including ENOSYS.
 * Notes: Never emulate this with a check followed by rename.
 */
static inline int aishell_renameat2(int from, const char *source, int to,
                                   const char *target, unsigned int flags)
{
#ifdef SYS_renameat2
    return (int)syscall(SYS_renameat2, from, source, to, target, flags);
#else
    (void)from; (void)source; (void)to; (void)target; (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}
#define renameat2 aishell_renameat2

/* Purpose: Erase credential storage even under optimization.
 * Args: bytes is writable for length bytes, or NULL when length is zero.
 * Rets: void. Notes: Volatile stores cannot be elided as dead stores.
 */
static inline void aishell_explicit_bzero(void *bytes, size_t length)
{
    volatile unsigned char *p = bytes;
    while (length--)
        *p++ = 0;
}
#define explicit_bzero aishell_explicit_bzero
#endif

/* Purpose: Attempt one nonblocking diagnostic write at the current offset.
 * Args: fd borrows a regular-file descriptor; record borrows one iovec.
 * Rets: Written byte count, or -1 with errno; no retry or blocking fallback.
 */
static inline ssize_t aishell_log_nowait(int fd, const struct iovec *record)
{
#ifdef __UCLIBC__
#if defined(__arm__) && defined(__ARM_EABI__) && defined(SYS_pwritev2)
    /* Linux pwritev2 takes six word arguments, not an aligned loff_t.
     * pos_l and pos_h each contain all ones: the signed offset is -1.
     * Source: Linux v5.10 fs/read_write.c SYSCALL_DEFINE6(pwritev2).
     * ARM syscall.tbl uses sys_pwritev2 directly, without an ARM shim.
     */
    return (ssize_t)syscall(SYS_pwritev2, fd, record, 1,
                            ~0UL, ~0UL, RWF_NOWAIT);
#else
    (void)fd; (void)record;
    errno = ENOSYS;
    return -1;
#endif
#else
    return pwritev2(fd, record, 1, -1, RWF_NOWAIT);
#endif
}
#endif
