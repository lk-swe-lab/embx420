/* Summary: Exercise new providers with a guard-page old host prefix.
 * Purpose: Preserve the required ABI and optional-export separation.
 */
#define _GNU_SOURCE
#include "module_abi.h" /* Old host prefix and required entry types. */
#include "fs_tool_abi.h" /* Optional typed provider entry type. */
#include <assert.h> /* assert. */
#include <dlfcn.h> /* dlopen, dlsym, dlclose, RTLD_NOW, RTLD_LOCAL. */
#include <stddef.h> /* offsetof. */
#include <string.h> /* memcpy, memset. */
#include <sys/mman.h> /* mmap, mprotect, munmap, PROT_*, MAP_*. */
#include <unistd.h> /* sysconf, _SC_PAGESIZE. */

/* Purpose: Pass only the original complete ABI-v1 prefix to every provider.
 * Args: argv contains paths to freshly built package DSOs.
 * Rets: 0 if each old-host load succeeds and the shorter prefix is rejected.
 */
int main(int argc, char **argv)
{
    assert(argc > 1);
    long page = sysconf(_SC_PAGESIZE);
    assert(page > 0);
    size_t length = (size_t)page;
    size_t prefix = offsetof(aishell_host_v1, explicit_only);
    assert(prefix < length);
    unsigned char *memory = mmap(NULL, length * 2, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(memory != MAP_FAILED);
    assert(mprotect(memory + length, length, PROT_NONE) == 0);
    aishell_host_v1 *host = (void *)(memory + length - prefix);
    memset(host, 0, prefix);
    host->size = (uint32_t)prefix;
    host->version = AISHELL_ABI_V1;
    for (int i = 1; i < argc; ++i) {
        void *handle = dlopen(argv[i], RTLD_NOW | RTLD_LOCAL);
        assert(handle != NULL);
        void *symbol = dlsym(handle, AISHELL_ENTRY);
        aishell_entry_v1 entry = NULL;
        assert(symbol != NULL && sizeof(entry) == sizeof(symbol));
        memcpy(&entry, &symbol, sizeof(entry));
        const aishell_module_v1 *module = entry(host);
        assert(module != NULL && module->command_count == 1);
        host->size = (uint32_t)prefix - 1;
        assert(entry(host) == NULL);
        host->size = (uint32_t)prefix;
        assert(dlclose(handle) == 0);
    }
    assert(munmap(memory, length * 2) == 0);
    return 0;
}
