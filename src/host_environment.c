/* Summary: Commit one parent environment assignment.
 * Purpose: Enforce the cooperative main-thread mutation boundary.
 */
#define _POSIX_C_SOURCE 200809L
#include "host_environment.h" /* host_environment_start. */
#include "module_runtime.h"   /* Provider registration and dispatch state. */
#include <errno.h>            /* errno, EBUSY, EINVAL. */
#include <pthread.h>          /* pthread_self, pthread_equal, pthread_t. */
#include <stdlib.h>           /* strdup, free, setenv. */
#include <string.h>           /* strdup. */

static pthread_t owner;
static int started;
static int busy;

/* Purpose: Change one value only at the owned dispatch boundary.
 * Args: name and value are borrowed, NUL-terminated strings.
 * Rets: 0 committed, -1 refused or failed with no environment change.
 * Notes: This does not synchronize unrelated native getenv/setenv calls.
 */
static int environment_set(const char *name, const char *value)
{
    if (!started || !pthread_equal(owner, pthread_self()) ||
        !module_runtime_environment_ready() || busy) {
        errno = EBUSY;
        return -1;
    }
    if (!name || !value || !*name) {
        errno = EINVAL;
        return -1;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
              *p == '_' || (p != (const unsigned char *)name &&
                            *p >= '0' && *p <= '9'))) {
            errno = EINVAL;
            return -1;
        }
    }
    busy = 1;
    char *key = strdup(name);
    char *text = strdup(value);
    int result = -1;
    if (key && text)
        result = setenv(key, text, 1);
    int error = errno;
    free(key);
    free(text);
    busy = 0;
    errno = error;
    return result;
}

/* Purpose: Bind the service to the initial main thread before module load.
 * Args: none. Rets: void.
 * Notes: Call once at explicit-host startup, before any workers exist.
 */
void host_environment_start(void)
{
    if (started)
        return;
    owner = pthread_self();
    started = 1;
    module_runtime_set_environment(environment_set);
}
