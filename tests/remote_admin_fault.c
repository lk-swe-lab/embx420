/* Summary: Inject one named fault in test-owned admin transactions.
 * Purpose: Exercise actual MCP encoding without a replacement remover.
 */
#define _GNU_SOURCE
#include <errno.h> /* errno, EIO, EPIPE. */
#include <fcntl.h> /* AT_REMOVEDIR. */
#include <stdlib.h> /* getenv. */
#include <string.h> /* strcmp, strncmp. */
#include <sys/socket.h> /* send. */
#include <unistd.h> /* close, unlinkat. */

static int detached, cleaned, published, fired;
/* Purpose: Read the selected test fault.
 * Args: name is a borrowed fault name.
 * Rets: Nonzero on a match.
 */
static int mode(const char *name)
{
    const char *value = getenv("AISHELL_ADMIN_FAULT");
    return value && !strcmp(value, name);
}
int __real_renameat2(int, const char *, int, const char *, unsigned int);
int __real_unlinkat(int, const char *, int);
int __real_close(int);
ssize_t __real_send(int, const void *, size_t, int);
/* Purpose: Inject a pre-detach fault or observe publication.
 * Args: a, b, c, d and f are renameat2 arguments.
 * Rets: Real status or -1 with injected errno.
 */
int __wrap_renameat2(int a, const char *b, int c, const char *d, unsigned int f)
{
    int removal = !strncmp(d, ".removed-", 9);
    if (removal && mode("detach") && !fired) {
        fired = 1;
        errno = EIO;
        return -1;
    }
    int result = __real_renameat2(a, b, c, d, f);
    if (!result && removal) detached = 1;
    if (!result && !strncmp(d, "hello-", 6)) published = 1;
    return result;
}
/* Purpose: Inject cleanup refusal and observe removed residue.
 * Args: fd, leaf and flags are unlinkat arguments.
 * Rets: Real status or -1 with injected errno.
 */
int __wrap_unlinkat(int fd, const char *leaf, int flags)
{
    if (detached && mode("cleanup") && !strcmp(leaf, "hello.md")) {
        fired = 1;
        errno = EIO;
        return -1;
    }
    int result = __real_unlinkat(fd, leaf, flags);
    if (!result && flags == AT_REMOVEDIR && !strncmp(leaf, ".removed-", 9))
        cleaned = 1;
    return result;
}
/* Purpose: Inject an error after the real close.
 * Args: fd is a descriptor owned by the host.
 * Rets: Real status or -1 with injected errno.
 */
int __wrap_close(int fd)
{
    int result = __real_close(fd);
    if (!fired && ((cleaned && mode("close")) ||
                   (published && !detached && mode("install-close")))) {
        fired = 1;
        errno = EIO;
        return -1;
    }
    return result;
}
/* Purpose: Drop one reply after committed removal.
 * Args: fd, data, size and flags are send arguments.
 * Rets: Real byte count or -1 with EPIPE.
 */
ssize_t __wrap_send(int fd, const void *data, size_t size, int flags)
{
    if (cleaned && mode("output") && !fired) {
        fired = 1;
        errno = EPIPE;
        return -1;
    }
    return __real_send(fd, data, size, flags);
}
