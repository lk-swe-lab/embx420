/* Summary: Fault the host's secure filesystem path primitive only.
 * Purpose: Prove that MCP never falls back when openat2 is unavailable.
 */
#define _GNU_SOURCE
#include <assert.h> /* assert. */
#include <errno.h> /* errno, ENOSYS. */
#include <linux/openat2.h> /* struct open_how, RESOLVE_NO_MAGICLINKS. */
#include <stdarg.h> /* va_list, va_start, va_arg, va_end. */
#include <stdlib.h> /* getenv. */
#include <sys/syscall.h> /* SYS_openat2. */
#include <stddef.h> /* size_t. */

long __real_syscall(long number, ...);

/* Purpose: Fail the MCP secure-open policy without faulting package ownership.
 * Args: number and varargs are the host's openat2 syscall arguments.
 * Rets: Real result or ENOSYS for the explicitly armed MCP policy.
 */
long __wrap_syscall(long number, ...)
{
    assert(number == SYS_openat2);
    va_list args;
    va_start(args, number);
    int root = va_arg(args, int);
    const char *path = va_arg(args, const char *);
    const struct open_how *how = va_arg(args, const struct open_how *);
    size_t size = va_arg(args, size_t);
    va_end(args);
    if (getenv("FS_NO_SECURE_OPEN") &&
        (how->resolve & RESOLVE_NO_MAGICLINKS)) {
        errno = ENOSYS;
        return -1;
    }
    return __real_syscall(number, root, path, how, size);
}
