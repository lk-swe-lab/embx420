#include <stdlib.h> /* getenv. */
#include <string.h> /* strcmp. */

#ifndef AISHELL_TEST_TEMP_PARENT
#error The test build must supply a private temporary parent.
#endif
char *__real_getenv(const char *name);
/* Purpose: Route HOME-less test I/O to scratch without adding env variables.
 * Args: name is a borrowed environment key.
 * Rets: Actual value, except the test-only TMPDIR filesystem default.
 * Notes: env reads environ directly; neither HOME nor environ is changed.
 */
char *__wrap_getenv(const char *name)
{
    char *value = __real_getenv(name);
    if (!strcmp(name, "TMPDIR") && (!value || !*value))
        return AISHELL_TEST_TEMP_PARENT;
    return value;
}
