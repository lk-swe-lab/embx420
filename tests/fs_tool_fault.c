/* Summary: Inject errors into real typed package callbacks.
 * Purpose: Check no-overwrite and committed truth without board access.
 */
#define _GNU_SOURCE
#include "fs_tool_abi.h" /* Package callback types and byte limits. */
#include <assert.h> /* assert. */
#include <errno.h> /* errno, EIO, EINTR, ENOSYS, EXDEV. */
#include <fcntl.h> /* openat, O_* flags. */
#include <stdarg.h> /* va_list, va_start, va_arg, va_end. */
#include <stdlib.h> /* getenv. */
#include <string.h> /* memcmp. */
#include <sys/syscall.h> /* SYS_renameat2. */
#include <unistd.h> /* pread, write, close, unlinkat. */

extern const aishell_fs_tool_v1 cmd_cat_fs_tool, cmd_head_fs_tool;
extern const aishell_fs_tool_v1 cmd_tail_fs_tool, cmd_stat_fs_tool;
extern const aishell_fs_tool_v1 cmd_pwd_fs_tool, cmd_touch_fs_tool;
extern const aishell_fs_tool_v1 cmd_mkdir_fs_tool, cmd_cp_fs_tool;
extern const aishell_fs_tool_v1 cmd_mv_fs_tool;

static enum {
    NONE, READ_ERROR, READ_INTERRUPTED, WRITE_PARTIAL, WRITE_ERROR,
    LINK_ERROR, CLOSE_ERROR, RENAME_UNSUPPORTED, RENAME_CROSS_DEVICE,
    DEVICE_METADATA
} fault;
static unsigned int attempts;
int __real_fstat(int fd, struct stat *info);
ssize_t __real_pread(int fd, void *data, size_t size, off_t offset);

/* Purpose: Model device metadata without opening any real device.
 * Args: fd/info are borrowed fstat arguments. Rets: Real stat result.
 */
int __wrap_fstat(int fd, struct stat *info)
{
    int result = __real_fstat(fd, info);
    if (!result && fault == DEVICE_METADATA)
        info->st_mode = (info->st_mode & 07777) | S_IFCHR;
    return result;
}
ssize_t __real_write(int fd, const void *data, size_t size);
int __real_close(int fd);
int __real_linkat(int first, const char *a, int second,
                   const char *b, int flags);
long __real_syscall(long number, ...);

/* Purpose: Fail one bounded resource read or all permitted EINTR retries.
 * Args: fd/data/size/offset are the real pread arguments.
 * Rets: Real byte count or injected error.
 */
ssize_t __wrap_pread(int fd, void *data, size_t size, off_t offset)
{
    assert(fault != DEVICE_METADATA);
    if (fault == READ_ERROR || fault == READ_INTERRUPTED) {
        ++attempts;
        errno = fault == READ_ERROR ? EIO : EINTR;
        return -1;
    }
    return __real_pread(fd, data, size, offset);
}

/* Purpose: Fail a copy after an actual partial anonymous-inode write.
 * Args: fd/data/size are the real write arguments.
 * Rets: Real byte count or injected error.
 */
ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    if (fault == WRITE_PARTIAL && size) {
        fault = WRITE_ERROR;
        return __real_write(fd, data, 1);
    }
    if (fault == WRITE_ERROR) {
        errno = EIO;
        return -1;
    }
    return __real_write(fd, data, size);
}

/* Purpose: Fail publication before any named destination exists.
 * Args: first/a/second/b/flags are the real linkat arguments.
 * Rets: Real result or EIO.
 */
int __wrap_linkat(int first, const char *a, int second,
                  const char *b, int flags)
{
    if (fault == LINK_ERROR) {
        errno = EIO;
        return -1;
    }
    return __real_linkat(first, a, second, b, flags);
}

/* Purpose: Report a real close failure after releasing the descriptor.
 * Args: fd is owned by the package.
 * Rets: Real result or one injected EIO.
 */
int __wrap_close(int fd)
{
    int result = __real_close(fd);
    if (fault == CLOSE_ERROR) {
        fault = NONE;
        errno = EIO;
        return -1;
    }
    return result;
}

/* Purpose: Refuse rename support and cross-device migration deterministically.
 * Args: number must be the package's renameat2 syscall.
 * Rets: Real syscall result or injected error; no fallback.
 */
long __wrap_syscall(long number, ...)
{
    assert(number == SYS_renameat2);
    va_list args;
    va_start(args, number);
    int first = va_arg(args, int);
    const char *source = va_arg(args, const char *);
    int second = va_arg(args, int);
    const char *destination = va_arg(args, const char *);
    unsigned int flags = va_arg(args, unsigned int);
    va_end(args);
    if (fault == RENAME_UNSUPPORTED || fault == RENAME_CROSS_DEVICE) {
        errno = fault == RENAME_UNSUPPORTED ? ENOSYS : EXDEV;
        return -1;
    }
    return __real_syscall(number, first, source, second, destination, flags);
}

/* Purpose: Confirm that a named destination remains absent.
 * Args: root is borrowed; name is a test-owned leaf.
 * Rets: void; assertion failure stops the test.
 */
static void absent(int root, const char *name)
{
    struct stat info;
    assert(fstatat(root, name, &info, AT_SYMLINK_NOFOLLOW) == -1);
    assert(errno == ENOENT);
}

/* Purpose: Exercise real callbacks and failure commit boundaries.
 * Args: argv[1] is a new private empty directory made by the test runner.
 * Rets: 0 only if all invariants hold.
 */
int main(int argc, char **argv)
{
    assert(argc == 2);
    int root = open(argv[1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    assert(root >= 0);
    int source = openat(root, "source", O_CREAT | O_EXCL | O_RDWR, 0640);
    assert(source >= 0);
    const unsigned char bytes[] = {'a', '\n', 0, 255, '\n', 'z'};
    assert(write(source, bytes, sizeof(bytes)) == (ssize_t)sizeof(bytes));
    assert(lseek(source, 3, SEEK_SET) == 3);
    int flags_before = fcntl(source, F_GETFL);
    aishell_fs_result out = {0};
    assert(cmd_pwd_fs_tool.run(root, 0, &out) == 0);
    assert(cmd_stat_fs_tool.run(source, 0, &out) == 0);
    assert(out.info.st_size == (off_t)sizeof(bytes));
    assert(cmd_cat_fs_tool.run(source, 0, &out) == 0);
    assert(out.length == sizeof(bytes));
    assert(memcmp(out.data, bytes, sizeof(bytes)) == 0);
    assert(cmd_head_fs_tool.run(source, 1, &out) == 0);
    assert(out.length == 2);
    assert(cmd_tail_fs_tool.run(source, 1, &out) == 0);
    assert(out.length == 1 && out.data[0] == 'z');
    fault = DEVICE_METADATA;
    assert(cmd_cat_fs_tool.run(source, 0, &out) == -1);
    fault = READ_ERROR;
    assert(cmd_cat_fs_tool.run(source, 0, &out) == -1);
    fault = READ_INTERRUPTED;
    attempts = 0;
    assert(cmd_cat_fs_tool.run(source, 0, &out) == -1);
    assert(attempts == 9);
    fault = WRITE_PARTIAL;
    out = (aishell_fs_result){0};
    assert(cmd_cp_fs_tool.write(root, "source", "partial", source, &out));
    assert(!out.committed);
    absent(root, "partial");
    fault = LINK_ERROR;
    out = (aishell_fs_result){0};
    assert(cmd_cp_fs_tool.write(root, "source", "linkfail", source, &out));
    assert(!out.committed);
    absent(root, "linkfail");
    fault = CLOSE_ERROR;
    out = (aishell_fs_result){0};
    assert(cmd_cp_fs_tool.write(root, "source", "copied", source, &out));
    assert(out.committed);
    int copied = openat(root, "copied", O_RDONLY | O_NOFOLLOW);
    assert(copied >= 0);
    unsigned char copy[sizeof(bytes)];
    assert(pread(copied, copy, sizeof(copy), 0) == (ssize_t)sizeof(copy));
    assert(memcmp(copy, bytes, sizeof(copy)) == 0);
    assert(close(copied) == 0);
    fault = CLOSE_ERROR;
    out = (aishell_fs_result){0};
    assert(cmd_touch_fs_tool.write(root, "created", NULL, -1, &out));
    assert(out.committed);
    fault = NONE;
    out = (aishell_fs_result){0};
    assert(cmd_touch_fs_tool.write(root, "source", NULL, -1, &out));
    assert(!out.committed && errno == EEXIST);
    assert(cmd_mkdir_fs_tool.write(root, "directory", NULL, -1, &out) == 0);
    assert(out.committed);
    for (int i = 0; i < 2; ++i) {
        fault = i ? RENAME_CROSS_DEVICE : RENAME_UNSUPPORTED;
        out = (aishell_fs_result){0};
        assert(cmd_mv_fs_tool.write(root, "source", "moved", source, &out));
        assert(!out.committed);
        absent(root, "moved");
    }
    fault = NONE;
    out = (aishell_fs_result){0};
    assert(cmd_mv_fs_tool.write(root, "source", "copied", source, &out));
    assert(!out.committed && errno == EEXIST);
    assert(cmd_mv_fs_tool.write(root, "source", "moved", source, &out) == 0);
    assert(out.committed);
    assert(lseek(source, 0, SEEK_CUR) == 3);
    assert(fcntl(source, F_GETFL) == flags_before);
    assert(close(source) == 0);
    assert(close(root) == 0);
    return 0;
}
