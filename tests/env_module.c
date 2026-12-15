/* Summary: Test env callbacks with synthetic vectors and controlled faults.
 * Purpose: Check duplicate entries and borrowed process state directly.
 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h> /* assert. */
#include <errno.h>  /* errno, ENOMEM. */
#include <stdio.h>  /* FILE, tmpfile, fflush, fread, fclose, fileno, puts. */
#include <stdlib.h> /* malloc, free. */
#include <string.h> /* strcmp, memcmp, strlen. */
#include <unistd.h> /* dup, dup2, close, optarg, optind, opterr, optopt. */

static int fail_at, allocations;

/* Purpose: Fault only module-owned malloc calls, not Argtable internals.
 * Args: size is the requested byte count.
 * Rets: Owned storage or NULL with ENOMEM.
 */
static void *env_test_malloc(size_t size)
{
    if (++allocations == fail_at) {
        errno = ENOMEM;
        return NULL;
    }
    return malloc(size);
}
#define malloc env_test_malloc
#include "cmd_env.c" /* Actual module callbacks with local allocation seam. */
#undef malloc

/* Purpose: Run the actual spec and compare complete output bytes.
 * Args: argc/argv are borrowed; expected/status are independent oracles.
 * Rets: void; asserts on failure.
 */
static void check(int argc, char **argv, const char *expected, int status)
{
    int output = dup(1), error = dup(2);
    assert(output >= 0 && error >= 0);
    FILE *capture = tmpfile(), *diagnostic = tmpfile();
    assert(capture && diagnostic);
    fflush(NULL);
    assert(dup2(fileno(capture), 1) == 1);
    assert(dup2(fileno(diagnostic), 2) == 2);
    char *saved[8];
    assert(argc < 8);
    for (int i = 0; i < argc; ++i)
        saved[i] = argv[i];
    char marker[] = "sentinel";
    optind = 47;
    opterr = 53;
    optopt = 59;
    optarg = marker;
    allocations = 0;
    int result = cmd_env_spec.run(argc, argv);
    fflush(NULL);
    assert(dup2(output, 1) == 1 && dup2(error, 2) == 2);
    close(output);
    close(error);
    assert(result == status);
    assert(optind == 47 && opterr == 53 && optopt == 59 && optarg == marker);
    for (int i = 0; i < argc; ++i)
        assert(argv[i] == saved[i]);
    rewind(capture);
    char bytes[2048];
    size_t size = fread(bytes, 1, sizeof(bytes), capture);
    assert(size == strlen(expected));
    assert(memcmp(bytes, expected, size) == 0);
    assert(fseek(diagnostic, 0, SEEK_END) == 0);
    if (status == 0)
        assert(ftell(diagnostic) == 0);
    fclose(capture);
    fclose(diagnostic);
}

/* Purpose: Verify callbacks without consulting any inherited variable values.
 * Args: none.
 * Rets: Zero after all assertions pass.
 */
int main(void)
{
    char first[] = "B=first=tail", duplicate[] = "B=second";
    char empty[] = "A=", malformed[] = "NO_EQUALS", nameless[] = "=ignored";
    char high[] = "\377=raw", utf[] = "Z=\303\251";
    char *synthetic[] = {first, duplicate, malformed, nameless, empty, utf,
                         NULL};
    environ = synthetic;
    char *plain[] = {"env", NULL};
    char *json[] = {"env", "--json", NULL};
    check(1, plain, "A=\nB=first=tail\nZ=\303\251\n", 0);
    check(2, json, "{\"env\":{\"A\":\"\",\"B\":\"first=tail\","
                   "\"Z\":\"\303\251\"}}\n", 0);
    assert(environ == synthetic && synthetic[0] == first);
    assert(strcmp(first, "B=first=tail") == 0);
    assert(strcmp(duplicate, "B=second") == 0);
    fail_at = 1;
    check(1, plain, "", 1);
    fail_at = 2;
    check(1, plain, "", 1);
    fail_at = 0;
    char *invalid[] = {high, NULL};
    environ = invalid;
    check(1, plain, "\377=raw\n", 0);
    check(2, json, "", 1);
    char *none[] = {NULL};
    environ = none;
    check(1, plain, "", 0);
    check(2, json, "{\"env\":{}}\n", 0);
    environ = NULL;
    check(2, json, "{\"env\":{}}\n", 0);
    char *bad[] = {"env", NULL, NULL};
    check(2, bad, "", 2);
    char *dash[] = {"env", "-h-", NULL};
    check(2, dash, "", 2);
    assert(cmd_env_spec.run(0, NULL) == 2);
    assert(cmd_env_spec.visit_metadata(NULL, NULL) == -1);
    puts("env module: all synthetic-vector and state assertions passed");
    return 0;
}
