/* Summary: Check export ABI, state ownership and failure paths.
 * Purpose: Exercise only known benign values in a synthetic process.
 */
#define _GNU_SOURCE
#include "cmd_export.h"       /* Command callbacks and binding. */
#include "host_environment.h" /* Main-thread service startup. */
#include "module_runtime.h"   /* Actual runtime state and API. */
#include <assert.h>           /* assert. */
#include <errno.h>            /* errno, ENOMEM, EIO. */
#include <pthread.h>          /* pthread_create, pthread_join. */
#include <stddef.h>           /* offsetof. */
#include <stdio.h>            /* puts. */
#include <stdlib.h>           /* getenv, free. */
#include <string.h>           /* strcmp, memcpy. */
#include <sys/mman.h>         /* mmap, mprotect, munmap. */
#include <unistd.h>           /* write, sysconf, getopt globals. */

static int fail_copy, copies, fail_set, fail_output, reenter;
static int nested_result;
static const aishell_host_v1 *host;
char *__real_strdup(const char *);
int __real_setenv(const char *, const char *, int);
ssize_t __real_write(int, const void *, size_t);

/* Purpose: Fault only provider-owned copies and probe same-thread reentry.
 * Args: text is borrowed. Rets: Owned copy or NULL.
 */
char *__wrap_strdup(const char *text)
{
    if (reenter) {
        reenter = 0;
        nested_result = host->environment_set("FIX28_OTHER", "nested");
    }
    if (fail_copy && ++copies == fail_copy) {
        errno = ENOMEM;
        return NULL;
    }
    return __real_strdup(text);
}

/* Purpose: Simulate a libc resource refusal before mutation.
 * Args: Inputs follow setenv. Rets: libc result or -1.
 */
int __wrap_setenv(const char *name, const char *value, int overwrite)
{
    if (fail_set) {
        errno = ENOMEM;
        return -1;
    }
    return __real_setenv(name, value, overwrite);
}

/* Purpose: Inject a reporting error without changing the provider result.
 * Args: Inputs follow write. Rets: write result or -1.
 */
ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    if (fail_output && fd == STDOUT_FILENO) {
        errno = EIO;
        return -1;
    }
    return __real_write(fd, data, size);
}

/* Purpose: Require refusal from a real non-owner thread.
 * Args: data is unused. Rets: NULL.
 */
static void *wrong_thread(void *data)
{
    (void)data;
    assert(host->environment_set("FIX28_MARKER", "wrong-thread") == -1);
    return NULL;
}

/* Purpose: Check that every refused transaction preserves the old value.
 * Args: none. Rets: void.
 */
static void unchanged(void)
{
    assert(!strcmp(getenv("FIX28_MARKER"), "before"));
}

/* Purpose: Exercise size-gated service access next to an unreadable page.
 * Args: none. Rets: void.
 */
static void old_hosts(void)
{
    char *args[] = {"export", "FIX28_MARKER=after", NULL};
    char *help[] = {"export", "--help", NULL};
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char *memory = mmap(NULL, page * 2, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(memory != MAP_FAILED);
    assert(!mprotect(memory + page, page, PROT_NONE));
    size_t tail = offsetof(aishell_host_v1, environment_set);
    for (size_t size = tail; size < sizeof(*host); ++size) {
        /* The table starts at pointer alignment, with no complete tail. */
        aishell_host_v1 *old = (void *)(memory + page - tail);
        memcpy(old, host, tail);
        old->size = (uint32_t)size;
        export_bind(old);
        assert(cmd_export_spec.run(2, args) == 1);
        unchanged();
    }
    export_bind(NULL);
    assert(cmd_export_spec.run(2, args) == 1);
    assert(cmd_export_spec.run(2, help) == 0);
    aishell_host_v1 old = *host;
    old.environment_set = NULL;
    export_bind(&old);
    assert(cmd_export_spec.run(2, args) == 1);
    old.environment_set = host->environment_set;
    old.version = 0;
    assert(cmd_export_spec.run(2, args) == 1);
    export_bind(host);
    assert(!munmap(memory, page * 2));
}

/* Purpose: Run all assertions without exposing inherited environment values.
 * Args: none. Rets: 0 if all checks pass.
 */
int main(void)
{
    assert(getenv("FIX28_MARKER") != NULL);
    unchanged();
    host_environment_start();
    host = module_runtime_api();
    export_bind(host);
    assert(host->environment_set != NULL);
    assert(host->environment_set("FIX28_MARKER", "prepare") == -1);
    unchanged();
    module_runtime_legacy(1);
    module_runtime_workers(1);
    assert(host->environment_set("FIX28_MARKER", "worker") == -1);
    module_runtime_workers(0);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, wrong_thread, NULL));
    assert(!pthread_join(thread, NULL));
    unchanged();
    module_runtime_legacy(1);
    assert(host->environment_set("FIX28_MARKER", "nested") == -1);
    module_runtime_legacy(0);
    unchanged();
    reenter = 1;
    assert(!host->environment_set("FIX28_MARKER", "before"));
    assert(nested_result == -1 && getenv("FIX28_OTHER") == NULL);
    for (int i = 1; i <= 2; ++i) {
        fail_copy = i;
        copies = 0;
        assert(host->environment_set("FIX28_MARKER", "after") == -1);
        fail_copy = 0;
        unchanged();
    }
    fail_set = 1;
    assert(host->environment_set("FIX28_MARKER", "after") == -1);
    fail_set = 0;
    unchanged();
    assert(host->environment_set("1BAD", "x") == -1);
    assert(host->environment_set(NULL, "x") == -1);
    assert(host->environment_set("OK", NULL) == -1);
    unchanged();
    old_hosts();
    char *invalid[] = {"export", "FIX28_MARKER", NULL};
    assert(cmd_export_spec.run(2, invalid) == 2);
    unchanged();
    char *multiple[] = {"export", "FIX28_MARKER=bad", "OTHER=x", NULL};
    assert(cmd_export_spec.run(3, multiple) == 2);
    unchanged();
    char *bad[] = {"export", "--json", "FIX28_MARKER=\xff", NULL};
    assert(cmd_export_spec.run(3, bad) == 2);
    unchanged();
    char *null_arg[] = {"export", NULL};
    assert(cmd_export_spec.run(2, null_arg) == 2);
    assert(cmd_export_spec.run(0, NULL) == 2);
    char *args[] = {"export", "FIX28_MARKER=after", "--json", NULL};
    char *saved[4];
    memcpy(saved, args, sizeof(saved));
    optind = 7;
    opterr = 3;
    optopt = 11;
    optarg = args[1];
    fail_output = 1;
    assert(cmd_export_spec.run(3, args) == 1);
    fail_output = 0;
    assert(!strcmp(getenv("FIX28_MARKER"), "after"));
    assert(!memcmp(args, saved, sizeof(saved)));
    assert(optind == 7 && opterr == 3 && optopt == 11 && optarg == args[1]);
    module_runtime_legacy(0);
    assert(!module_runtime_environment_ready());
    puts("export-module-ok");
    return 0;
}
