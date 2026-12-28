#define _GNU_SOURCE
#include <assert.h>      /* assert. */
#include <errno.h>       /* errno, ENOSYS. */
#include <fcntl.h>       /* AT_FDCWD. */
#include <stdarg.h>      /* va_list. */
#include <stdint.h>      /* uintptr_t. */
#include <stdio.h>       /* puts. */
#include <string.h>      /* memset. */
#include <sys/syscall.h> /* SYS_renameat2, SYS_pwritev2. */
#include <sys/uio.h>     /* struct iovec. */
#include <unistd.h>      /* syscall. */
/* Model the SDK's missing wrappers; system headers remain native. */
#define __UCLIBC__ 1
#define __arm__ 1
#define __ARM_EABI__ 1
#include "linux_portability.h" /* Missing-libc routes under test. */

static volatile int calls;
static volatile int mode;
/* Purpose: Observe the kernel ABI and return an injected kernel result.
 * Args: number and variadic words are the syscall arguments.
 * Rets: Injected error, or successful byte count.
 */
long __wrap_syscall(long number, ...)
{
    va_list ap;
    va_start(ap, number);
    ++calls;
    if (number == SYS_renameat2) {
        assert(va_arg(ap, int) == AT_FDCWD);
        assert(strcmp(va_arg(ap, const char *), "source") == 0);
        assert(va_arg(ap, int) == AT_FDCWD);
        assert(strcmp(va_arg(ap, const char *), "target") == 0);
        assert(va_arg(ap, unsigned int) == RENAME_NOREPLACE);
    } else {
        assert(number == SYS_pwritev2);
        assert(va_arg(ap, int) == 2);
        const struct iovec *v = va_arg(ap, const struct iovec *);
        assert(v->iov_len == 4 && !memcmp(v->iov_base, "test", 4));
        assert(va_arg(ap, int) == 1);
        assert(va_arg(ap, unsigned long) == ~0UL);
        assert(va_arg(ap, unsigned long) == ~0UL);
        assert(va_arg(ap, int) == RWF_NOWAIT);
    }
    va_end(ap);
    if (mode) {
        errno = mode;
        return -1;
    }
    return number == SYS_pwritev2 ? 4 : 0;
}
/* Purpose: Test missing-libc success, refusal and non-elidable wipe.
 * Args: none. Rets: 0 on all assertions.
 */
int main(void)
{
    struct iovec record = {(void *)"test", 4};
    assert(!renameat2(AT_FDCWD, "source", AT_FDCWD,
                      "target", RENAME_NOREPLACE));
    assert(calls == 1);
    for (int i = 0; i < 2; ++i) {
        mode = i ? EEXIST : ENOSYS;
        assert(renameat2(AT_FDCWD, "source", AT_FDCWD,
                         "target", RENAME_NOREPLACE) == -1);
        assert(errno == mode && calls == i + 2);
    }
    mode = 0;
    assert(aishell_log_nowait(2, &record) == 4);
    for (int i = 0; i < 3; ++i) {
        mode = i == 0 ? ENOSYS : i == 1 ? EOPNOTSUPP : EAGAIN;
        int before = calls;
        assert(aishell_log_nowait(2, &record) == -1);
        assert(errno == mode && calls == before + 1);
    }
    unsigned char secret[8192];
    memset(secret, 0xa5, sizeof(secret));
    explicit_bzero(secret, sizeof(secret));
    for (size_t i = 0; i < sizeof(secret); ++i)
        assert(secret[i] == 0);
    explicit_bzero(NULL, 0);
    puts("PASS: atomic rename ABI, fail-closed errors, six-word NOWAIT, wipe");
    return 0;
}
