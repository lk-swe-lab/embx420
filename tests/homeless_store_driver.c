#define _GNU_SOURCE
#include "pkg_fs.h" /* pkg_root_open, pkg_root_close. */
#include <assert.h> /* assert. */
#include <dirent.h> /* opendir, readdir, closedir. */
#include <fcntl.h> /* openat, O_*. */
#include <stdio.h> /* puts, printf, fflush. */
#include <stdlib.h> /* getenv, exit. */
#include <string.h> /* strcmp, strcpy. */
#include <sys/stat.h> /* fstat, mkdirat. */
#include <sys/wait.h> /* waitpid. */
#include <errno.h> /* errno, EIO, EEXIST. */
#include <stdarg.h> /* va_list, va_start, va_arg, va_end. */
#include <sys/random.h> /* getrandom. */
#include <unistd.h> /* close, fork, getpid, unlinkat. */

static const char *action;
static int pin = -1, faulted;
int __real_openat(int fd, const char *path, int flags, ...);
int __real_fstat(int fd, struct stat *st);
int __real_fstatat(int fd, const char *path, struct stat *st, int flags);
int __real_fchmod(int fd, mode_t mode);
int __real_mkdirat(int fd, const char *path, mode_t mode);
ssize_t __real_getrandom(void *bytes, size_t length, unsigned flags);
int __real_atexit(void (*callback)(void));
/* Purpose: Inject an actual pin-open failure after successful mkdir.
 * Args: fd/path/flags/mode are the real openat arguments.
 * Rets: Real descriptor or a selected single error.
 */
int __wrap_openat(int fd, const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    int root = !strncmp(path, ".aishell-", 9);
    if (root && (!strcmp(action, "fail-pin") ||
                 !strcmp(action, "fail-dual"))) {
        errno = EIO;
        return -1;
    }
    int result = __real_openat(fd, path, flags, mode);
    if (root)
        pin = result;
    return result;
}
/* Purpose: Fail a selected pin stat without populating its output.
 * Args: fd/st are the real fstat arguments.
 * Rets: Real status or injected EIO.
 */
int __wrap_fstat(int fd, struct stat *st)
{
    if (fd == pin && !strcmp(action, "fail-stat") && !faulted++) {
        errno = EIO;
        return -1;
    }
    return __real_fstat(fd, st);
}
/* Purpose: Fail independent endpoint observations without output bytes.
 * Args: fd/path/st/flags are the real fstatat arguments.
 * Rets: Real status or injected EIO.
 */
int __wrap_fstatat(int fd, const char *path, struct stat *st, int flags)
{
    if (!strncmp(path, ".aishell-", 9) &&
        !strcmp(action, "fail-dual")) {
        errno = EIO;
        return -1;
    }
    return __real_fstatat(fd, path, st, flags);
}
/* Purpose: Fail secure permission normalization once.
 * Args: fd/mode are the real fchmod arguments.
 * Rets: Real status or injected EIO.
 */
int __wrap_fchmod(int fd, mode_t mode)
{
    if (fd == pin && !strcmp(action, "fail-chmod")) {
        errno = EIO;
        return -1;
    }
    return __real_fchmod(fd, mode);
}
/* Purpose: Exercise bounded name collisions without creating a directory.
 * Args: fd/path/mode are the real mkdirat arguments.
 * Rets: Real status or EEXIST.
 */
int __wrap_mkdirat(int fd, const char *path, mode_t mode)
{
    if (!strcmp(action, "fail-collision")) {
        errno = EEXIST;
        return -1;
    }
    return __real_mkdirat(fd, path, mode);
}
/* Purpose: Exercise failure to obtain an unpredictable private name.
 * Args: bytes/length/flags are the real getrandom arguments.
 * Rets: Real byte count or EIO.
 */
ssize_t __wrap_getrandom(void *bytes, size_t length, unsigned flags)
{
    if (!strcmp(action, "fail-random")) {
        errno = EIO;
        return -1;
    }
    return __real_getrandom(bytes, length, flags);
}
/* Purpose: Exercise rollback when normal-exit registration fails.
 * Args: callback is the real exit callback.
 * Rets: Real status or failure.
 */
int __wrap_atexit(void (*callback)(void))
{
    return !strcmp(action, "fail-exit") ? -1 : __real_atexit(callback);
}

static const char *temporary;
char *__real_getenv(const char *name);
/* Purpose: Redirect only temporary-filesystem discovery in this test.
 * Args: name is the libc lookup key.
 * Rets: Borrowed test parent or the unchanged real environment value.
 */
char *__wrap_getenv(const char *name)
{
    return !strcmp(name, "TMPDIR") ? (char *)temporary : __real_getenv(name);
}
/* Purpose: Count live descriptors without counting the observation handle.
 * Args: none.
 * Rets: Number of live descriptors.
 */
static int descriptors(void)
{
    DIR *dir = opendir("/proc/self/fd");
    assert(dir);
    int count = -1;
    while (readdir(dir))
        ++count;
    assert(closedir(dir) == 0);
    return count;
}
/* Purpose: Exercise a real private store under an unchanged environment.
 * Args: argv supplies the private temporary parent and test action.
 * Rets: Zero after successful assertions.
 */
int main(int argc, char **argv)
{
    assert(argc == 3);
    temporary = argv[1];
    action = argv[2];
    pkg_root root;
    if (!strcmp(argv[2], "invalid-home")) {
        assert(pkg_root_open(&root, 1) == -1);
        return 0;
    }
    assert(getenv("HOME") == NULL);
    if (!strcmp(argv[2], "absent")) {
        assert(pkg_root_open_existing(&root) == 1);
        return 0;
    }
    if (!strncmp(argv[2], "fail", 4)) {
        int count = descriptors();
        assert(pkg_root_open(&root, 1) == -1);
        assert(descriptors() == count);
        return 0;
    }
    assert(pkg_root_open(&root, 1) == 0);
    struct stat st;
    assert(fstat(root.root, &st) == 0);
    assert((st.st_mode & 0777) == 0700 && st.st_uid == geteuid());
    assert(!strncmp(root.path, temporary, strlen(temporary)));
    int count = descriptors();
    for (int i = 0; i < 50; ++i) {
        pkg_root other;
        assert(pkg_root_close(&root) == 0);
        assert(pkg_root_open_existing(&other) == 0);
        root = other;
        assert(descriptors() == count);
    }
    if (!strcmp(argv[2], "fork")) {
        pid_t child = fork();
        assert(child >= 0);
        if (!child)
            exit(0);
        int status;
        assert(waitpid(child, &status, 0) == child && status == 0);
        assert(faccessat(root.root, ".lock", F_OK, 0) == 0);
    }
    assert(mkdirat(root.root, "payload", 0700) == 0);
    int fd = openat(root.root, "payload/bytes", O_CREAT | O_WRONLY, 0600);
    assert(fd >= 0 && close(fd) == 0);
    assert(symlinkat("/", root.root, "not-followed") == 0);
    printf("%s\n", root.path);
    fflush(stdout);
    if (!strcmp(argv[2], "hold")) {
        char c;
        assert(read(STDIN_FILENO, &c, 1) == 1);
    }
    assert(pkg_root_close(&root) == 0);
    assert(getenv("HOME") == NULL);
    return 0;
}
