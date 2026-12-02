#define _GNU_SOURCE
#include "host_pkg_list.h"  /* Typed adapter and result lifetime. */
#include "module_runtime.h" /* Host ABI table and provider configuration. */
#include "pkg_fs.h"         /* pkg_root, pkg_root_open. */
#include "pkg_json.h"       /* pj_parse, pj_free. */
#include <assert.h>         /* assert. */
#include <dirent.h>         /* DIR and struct dirent. */
#include <dlfcn.h>          /* dlsym, dlopen, dlclose, RTLD_*. */
#include <errno.h>          /* errno, EIO, EMFILE, ENOENT, ENOMEM, EINVAL. */
#include <fcntl.h>          /* open, fcntl, F_OFD_SETLK, O_RDWR. */
#include <stdarg.h>         /* va_list, va_start, va_arg, va_end. */
#include <stdio.h>          /* printf, snprintf. */
#include <stdlib.h>         /* malloc, free, getenv, strtoul. */
#include <string.h>         /* memcpy, strcmp, strlen, strncmp. */
#include <sys/stat.h>       /* fstat, fstatat, struct stat. */
#include <unistd.h>         /* close. */

static const char *fault;
static int injected, store_opens, fault_fd = -1;
static int fault_scan, outer_fault;
static size_t copied_rows;
static int interrupts;
static int interrupt_limit;
static int interrupt_probe, bounded_mode;
static size_t root_entries, nested_entries;
static size_t expected_root, expected_nested;
static DIR *outer_scan;
int __real_pkg_root_open(pkg_root *root, int create);
int __real_pkg_root_open_existing(pkg_root *root);
int __real_pkg_list_run_bounded(pkg_list_request request, pkg_list_sink sink,
                                void *context);
struct dirent *__real_readdir(DIR *dir);
int __real_openat(int dir, const char *path, int flags, ...);
ssize_t __real_read(int fd, void *buf, size_t count);
int __real_fstat(int fd, struct stat *info);
int __real_fstatat(int dir, const char *path, struct stat *info, int flags);
int __real_close(int fd);
void *__real_calloc(size_t count, size_t size);
int __real_pkg_list_run(void *provider, pkg_list_request request,
                        pkg_list_sink sink, void *context, FILE *errors);

/* Purpose: Match the requested one-shot fault.
 * Args: name is the case name.
 * Rets: Nonzero if the fault is armed.
 */
static int armed(const char *name)
{
    return fault && store_opens && !injected && !strcmp(fault, name);
}

/* Purpose: Inject one selected error opening or reading an inventory file.
 * Args: dir, path, flags and any mode are forwarded on ordinary opens.
 * Rets: Descriptor or -1 with errno.
 */
int __wrap_openat(int dir, const char *path, int flags, ...)
{
    if (bounded_mode && !strcmp(path, ".lock"))
        assert(!(flags & (O_CREAT | O_TRUNC)));
    if (expected_root == 257)
        assert(root_entries < 257);
    if ((!strcmp(path, ".active") && armed("active-dir")) ||
        (!strncmp(path, "hello-", 6) && armed("release-dir"))) {
        ++injected;
        errno = EMFILE;
        return -1;
    }
    if (!strcmp(path, "metadata") && armed("payload-parent-open")) {
        ++injected;
        errno = EINVAL;
        return -1;
    }
    int fd;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode_t mode = va_arg(args, mode_t);
        va_end(args);
        fd = __real_openat(dir, path, flags, mode);
    } else {
        fd = __real_openat(dir, path, flags);
    }
    if (fd >= 0 && ((!strcmp(path, "pkg.json") && armed("manifest-read")) ||
                    (!strcmp(path, "pkg.json") &&
                     armed("manifest-read-einval")) ||
                    (!strcmp(path, "commands.json") &&
                     armed("metadata-read")) ||
                    (!strcmp(path, "hello") && armed("selection-read")) ||
                    (!strcmp(path, "hello") &&
                     armed("selection-read-einval")) ||
                    (!strcmp(path, "hello") && armed("selection-close")) ||
                    (!strcmp(path, ".active") && armed("active-fstat")) ||
                    (!strncmp(path, "hello-", 6) && armed("release-fstat")) ||
                    (!strcmp(path, ".mysh") && armed("root-fstat")) ||
                    (!strcmp(path, "pkg.json") && interrupt_limit)))
        fault_fd = fd;
    return fd;
}

/* Purpose: Fail one actual manifest, metadata or selection read.
 * Args: fd, buf and count are forwarded outside the fault.
 * Rets: Bytes read, EOF or -1 with errno.
 */
ssize_t __wrap_read(int fd, void *buf, size_t count)
{
    if (fd == fault_fd && interrupts < interrupt_limit &&
        (!interrupt_probe || count == 1)) {
        ++interrupts;
        errno = EINTR;
        return -1;
    }
    if (fd == fault_fd &&
        (armed("manifest-read") || armed("metadata-read") ||
         armed("selection-read") || armed("manifest-read-einval") ||
         armed("selection-read-einval"))) {
        int error = (armed("manifest-read-einval") ||
                     armed("selection-read-einval")) ? EINVAL : EIO;
        ++injected;
        errno = error;
        return -1;
    }
    return __real_read(fd, buf, count);
}

/* Purpose: Fail a stat after a known directory was opened.
 * Args: fd and info are forwarded outside the fault.
 * Rets: 0 or -1 with errno.
 */
int __wrap_fstat(int fd, struct stat *info)
{
    if (fd == fault_fd && (armed("active-fstat") || armed("release-fstat") ||
                           armed("root-fstat"))) {
        int error = armed("active-fstat") ? EINVAL : ENOENT;
        ++injected;
        errno = error;
        return -1;
    }
    return __real_fstat(fd, info);
}

/* Purpose: Fail an entry observation in the nested record inventory.
 * Args: dir, path, info and flags are forwarded outside the fault.
 * Rets: 0 or -1 with errno.
 */
int __wrap_fstatat(int dir, const char *path, struct stat *info, int flags)
{
    if (expected_nested == 4097)
        assert(nested_entries < 4097);
    if (!strcmp(path, "pkg.json") && armed("inventory-fstatat")) {
        ++injected;
        errno = EINVAL;
        return -1;
    }
    return __real_fstatat(dir, path, info, flags);
}

/* Purpose: Inject a close error without leaking the actual descriptor.
 * Args: fd is passed to the actual close first.
 * Rets: 0 or -1 with errno.
 */
int __wrap_close(int fd)
{
    int status = __real_close(fd);
    if (fd == fault_fd && armed("selection-close")) {
        assert(status == 0);
        ++injected;
        errno = EINVAL;
        return -1;
    }
    return status;
}

/* Purpose: Fail one record or JSON-tree allocation in the scan.
 * Args: count and size are forwarded outside the fault.
 * Rets: Allocation or NULL with errno.
 */
void *__wrap_calloc(size_t count, size_t size)
{
    if ((count == 65 && armed("record-alloc")) ||
        (count == 1 && size == sizeof(pj_value) && armed("parse-alloc"))) {
        ++injected;
        errno = ENOMEM;
        return NULL;
    }
    return __real_calloc(count, size);
}

typedef struct {
    pkg_list_sink sink;
    void *context;
} observed_sink;

/* Purpose: Count rows only after the real adapter sink copies them.
 * Args: row is borrowed; context is an observed_sink.
 * Rets: Real sink status.
 */
static int observe_copy(const pkg_list_row *row, void *context)
{
    observed_sink *observer = context;
    int status = observer->sink(row, observer->context);
    if (status == 0)
        ++copied_rows;
    return status;
}

/* Purpose: Observe the actual adapter sink without replacing its behavior.
 * Args: provider, request, sink, context and errors go to the real provider.
 * Rets: Real provider status.
 */
int __wrap_pkg_list_run(void *provider, pkg_list_request request,
                        pkg_list_sink sink, void *context, FILE *errors)
{
    observed_sink observer = {sink, context};
    return __real_pkg_list_run(provider, request, observe_copy, &observer,
                               errors);
}

/* Purpose: Observe rows copied by the real bounded adapter sink.
 * Args: request, sink and context go to the real bounded operation.
 * Rets: Real operation status.
 */
int __wrap_pkg_list_run_bounded(pkg_list_request request, pkg_list_sink sink,
                                void *context)
{
    observed_sink observer = {sink, context};
    return __real_pkg_list_run_bounded(request, observe_copy, &observer);
}

/* Purpose: Count store opens without changing any store behavior.
 * Args: root and create are forwarded to the real operation.
 * Rets: The store result.
 */
int __wrap_pkg_root_open(pkg_root *root, int create)
{
    assert(!getenv("PKG_LIST_NO_STORE"));
    ++store_opens;
    return __real_pkg_root_open(root, create);
}

/* Purpose: Count bounded store opens without changing store behavior.
 * Args: root receives ownership.
 * Rets: The store result.
 */
int __wrap_pkg_root_open_existing(pkg_root *root)
{
    assert(!getenv("PKG_LIST_NO_STORE"));
    ++store_opens;
    return __real_pkg_root_open_existing(root);
}

/* Purpose: Inject a scan error after processing a real retained release.
 * Args: dir is borrowed and usually forwarded to the real operation.
 * Rets: A directory entry or NULL on EOF/error.
 */
struct dirent *__wrap_readdir(DIR *dir)
{
    assert(!getenv("PKG_LIST_NO_SCAN"));
    if (outer_scan == NULL)
        outer_scan = dir;
    if (dir != outer_scan && armed("nested-scan")) {
        ++injected;
        errno = EIO;
        return NULL;
    }
    if (fault_scan && dir == outer_scan && copied_rows == 1) {
        ++outer_fault;
        errno = EIO;
        return NULL;
    }
    struct dirent *entry = __real_readdir(dir);
    if (entry != NULL) {
        if (dir == outer_scan)
            ++root_entries;
        else
            ++nested_entries;
    }
    return entry;
}

/* Purpose: Prove the caller used its supplied host provider.
 * Args: request, sink and context are the provider's borrowed inputs.
 * Rets: Success or sink failure.
 */
static int probe_provider(void *api, pkg_list_request request,
                          pkg_list_sink sink, void *context, FILE *errors)
{
    (void)api;
    (void)errors;
    assert(request == PKG_LIST_EMPTY);
    const pkg_list_row row = {"provider-probe", "1.2.3", PKG_RETAINED};
    return sink(&row, context);
}

/* Purpose: Load the real pkg DSO with an exactly sized host table.
 * Args: path selects the DSO; size is its advertised client ABI size.
 * Rets: Module list status.
 */
static int module_list(const char *path, size_t size)
{
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    assert(library);
    void *symbol = dlsym(library, AISHELL_ENTRY);
    assert(symbol);
    aishell_entry_v1 entry;
    _Static_assert(sizeof(entry) == sizeof(symbol), "dlsym pointer size");
    memcpy(&entry, &symbol, sizeof(entry));
    aishell_host_v1 host = *module_runtime_api();
    assert(size <= sizeof(host));
    host.size = (uint32_t)size;
    void *table = malloc(size);
    assert(table);
    memcpy(table, &host, size);
    const aishell_module_v1 *module = entry(table);
    assert(module && module->command_count == 1);
    char *argv[] = {"pkg", "list", NULL};
    int status = module->commands[0]->run(2, argv);
    assert(dlclose(library) == 0);
    free(table);
    return status;
}

/* Purpose: Test for a leaked process lock before this process exits.
 * Args: none. Rets: void.
 */
static void verify_unlocked(void)
{
    char path[4096];
    int len =
        snprintf(path, sizeof(path), "%s/.mysh/pkgs/.lock", getenv("HOME"));
    assert(len > 0 && (size_t)len < sizeof(path));
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        assert(errno == ENOENT);
        return;
    }
    /* OFD locks conflict with process locks even in the same process. */
    struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    assert(fcntl(fd, F_OFD_SETLK, &lock) == 0);
    assert(close(fd) == 0);
}

/* Purpose: Call the decoded adapter, test a DSO, or render operation docs.
 * Args: argv selects a fixture or decoded JSON; no argument means omitted.
 * Rets: Operation status.
 */
int main(int argc, char **argv)
{
    module_runtime_set_explicit(1);
    host_pkg_list_enable();
    if (argc == 4 && strcmp(argv[1], "--module") == 0) {
        if (!getenv("PKG_LIST_NULL_TAIL"))
            module_runtime_set_pkg_list(probe_provider);
        else
            module_runtime_set_pkg_list(NULL);
        return module_list(argv[2], strtoul(argv[3], NULL, 10));
    }
    if (argc == 3 && strcmp(argv[1], "--doc") == 0)
        return pkg_list_write_doc(stdout, (pkg_list_format)atoi(argv[2])) != 0;
    bounded_mode = argc >= 2 && !strcmp(argv[1], "--bounded");
    if (bounded_mode) {
        --argc;
        ++argv;
    }
    assert(argc <= 2);
    fault = getenv("PKG_LIST_FAULT");
    fault_scan = getenv("PKG_LIST_SCAN_FAULT") != NULL;
    const char *retry = getenv("PKG_LIST_INTERRUPTS");
    interrupt_limit = retry ? atoi(retry) : 0;
    interrupt_probe = getenv("PKG_LIST_INTERRUPT_PROBE") != NULL;
    const char *root_limit = getenv("PKG_LIST_EXPECT_ROOT_ENTRIES");
    const char *nested_limit = getenv("PKG_LIST_EXPECT_NESTED_ENTRIES");
    expected_root = root_limit ? strtoul(root_limit, NULL, 10) : 0;
    expected_nested = nested_limit ? strtoul(nested_limit, NULL, 10) : 0;
    if (getenv("PKG_LIST_PROBE_PROVIDER"))
        module_runtime_set_pkg_list(probe_provider);
    pj_value *input = argc == 2 ? pj_parse(argv[1], strlen(argv[1])) : NULL;
    assert(argc != 2 || input != NULL);
    pkg_list_result result = {0};
    int status = bounded_mode ? host_pkg_list_collect_bounded(input, &result)
                              : host_pkg_list_collect(input, &result);
    pj_free(input);
    assert(status != PKG_LIST_INVALID || store_opens == 0);
    assert(status == 0 || (result.rows == NULL && result.count == 0));
    if (fault)
        assert(injected == 1);
    if (fault_scan)
        assert(outer_fault == 1 && copied_rows == 1 && status == PKG_LIST_FAILED);
    assert(interrupts == interrupt_limit);
    if (expected_root)
        assert(root_entries == expected_root);
    if (expected_nested)
        assert(nested_entries == expected_nested);
    const char *expected_copies = getenv("PKG_LIST_EXPECT_COPIES");
    if (expected_copies)
        assert(copied_rows == strtoul(expected_copies, NULL, 10));
    if (status == PKG_LIST_OK || status == PKG_LIST_LIMIT || fault_scan ||
        fault)
        verify_unlocked();
    for (size_t i = 0; i < result.count; ++i) {
        const pkg_list_row *row = &result.rows[i];
        printf("%s %s %s\n", row->name, row->version,
               pkg_selection_text(row->selection));
    }
    pkg_list_result_free(&result);
    return status;
}
