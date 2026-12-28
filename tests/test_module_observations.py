"""Check retained paths, including rejected native inspections."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FLAGS = os.environ.get('AISHELL_OBSERVATION_FLAGS', '').split()

FIXTURE = r'''
#include "module_abi.h"
static int run(int argc, char **argv) { (void)argc; (void)argv; return 17; }
static void usage(FILE *out) { fputs("Usage: fixture\n", out); }
static const cmd_spec_t spec = {"fixture", "Fixture", NULL, run, usage, NULL};
static const cmd_spec_t *const commands[] = {&spec};
static const aishell_module_v1 module = {
    sizeof(module), AISHELL_ABI_V1, sizeof(cmd_spec_t), 1, commands, NULL
};
#if !defined(MISSING)
AISHELL_EXPORT const aishell_module_v1 *aishell_module_entry_v1(
    const aishell_host_v1 *host)
{
    (void)host;
#if defined(INVALID)
    return NULL;
#else
    return &module;
#endif
}
#endif
'''

DRIVER = r'''
#define _GNU_SOURCE
#include "module_runtime.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
static size_t loader_calls;
extern void *__real_dlopen(const char *, int);
void *__wrap_dlopen(const char *path, int flags)
{
    ++loader_calls;
    return __real_dlopen(path, flags);
}
/* Weak probes let the old runtime reach a behavioral assertion. */
extern size_t module_runtime_observation_count(void) __attribute__((weak));
extern const char *module_runtime_observation_path(size_t, int *)
    __attribute__((weak));
extern int module_runtime_path_mapped(const char *) __attribute__((weak));
int main(int argc, char **argv)
{
    assert(argc == 5);
    assert(module_runtime_observation_count != NULL &&
           "retained native path inventory is missing");
    assert(module_runtime_observation_path != NULL);
    assert(module_runtime_path_mapped != NULL);
    assert(module_runtime_observation_count() == 0);
    assert(!module_runtime_path_mapped(NULL));
    assert(!module_runtime_path_mapped(argv[1]));
    int valid = 99;
    assert(module_runtime_observation_path(0, &valid) == NULL);
    assert(valid == 0);
    assert(module_runtime_inspect_quiet(NULL, argv[4]) == NULL);
    assert(module_runtime_observation_count() == 0);
    for (int i = 1; i <= 3; ++i) {
        char *path = strdup(argv[i]);
        assert(path != NULL);
        const cmd_spec_t *spec = module_runtime_inspect_quiet(NULL, path);
        assert((spec != NULL) == (i == 1));
        memset(path, 'x', strlen(path));
        free(path);
        assert(module_runtime_observation_count() == (size_t)i);
        const char *saved = module_runtime_observation_path((size_t)i - 1,
                                                           &valid);
        assert(saved != NULL && strcmp(saved, argv[i]) == 0);
        assert(valid == (i == 1));
        assert(module_runtime_path_mapped(argv[i]));
        assert(module_runtime_inspect_quiet(NULL, argv[i]) == spec);
        assert(module_runtime_observation_count() == (size_t)i);
        if (spec != NULL) {
            assert(link(argv[i], argv[4]) == 0);
            assert(unlink(argv[i]) == 0);
            assert(spec->run(0, NULL) == 17);
            assert(module_runtime_path_mapped(argv[i]));
        }
    }
    assert(module_runtime_observation_path(3, NULL) == NULL);
    module_runtime_workers(1);
    size_t before = loader_calls;
    assert(module_runtime_inspect_quiet(NULL, argv[4]) == NULL);
    assert(loader_calls == before);
    assert(module_runtime_observation_count() == 3);
    module_runtime_workers(0);
    assert(module_runtime_inspect_quiet(NULL, argv[4]) != NULL);
    assert(module_runtime_observation_count() == 4);
    assert(!strcmp(module_runtime_observation_path(3, &valid), argv[4]));
    assert(valid == 1);
    /* Bound distinct spelling records even when aliases share one handle. */
    for (size_t i = 4; i < 2048; ++i) {
        char *alias = NULL;
        assert(asprintf(&alias, "%s-%zu", argv[2], i) > 0);
        assert(link(argv[2], alias) == 0);
        assert(module_runtime_inspect_quiet(NULL, alias) == NULL);
        assert(module_runtime_path_mapped(alias));
        assert(unlink(alias) == 0);
        free(alias);
        assert(module_runtime_observation_count() == i + 1);
    }
    before = loader_calls;
    assert(module_runtime_inspect_quiet(NULL, "/not-inspected-at-capacity")
           == NULL);
    assert(loader_calls == before);
    assert(module_runtime_observation_count() == 2048);
    assert(module_runtime_inspect_quiet(NULL, argv[2]) == NULL);
    assert(loader_calls == before + 1);
    assert(module_runtime_observation_count() == 2048);
    puts("retained observation checks passed");
    return 0;
}
'''


RETIRE_DRIVER = r'''
#define _GNU_SOURCE
#include "module_runtime.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
static size_t calls;
void *__real_dlopen(const char *, int);
void *__wrap_dlopen(const char *path, int flags)
{
    ++calls;
    return __real_dlopen(path, flags);
}
int main(int argc, char **argv)
{
    assert(argc == 4 || argc == 5);
    const cmd_spec_t *spec = module_runtime_inspect_quiet(NULL, argv[2]);
    assert((spec == NULL) == (argc == 5));
    assert(module_runtime_observation_count() == 1);
    int fd = open(argv[1], O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    assert(fd >= 0);
    module_package_change change = {0};
    module_retirement retirement = {0};
    module_runtime_workers(1);
    assert(module_runtime_prepare_retire(&retirement, &change,
        "invalid", "1.0.0", argv[1], fd) == -1);
    assert(!module_runtime_retired("invalid", "1.0.0"));
    module_runtime_workers(0);
    assert(module_runtime_prepare_retire(&retirement, &change,
        "invalid", "1.0.0", argv[1], fd) == 0);
    module_runtime_finish_retire(&retirement, &change, 0);
    assert(!module_runtime_retired("invalid", "1.0.0"));
    assert(module_runtime_prepare_retire(&retirement, &change,
        "invalid", "1.0.0", argv[1], fd) == 0);
    module_runtime_finish_retire(&retirement, &change, 1);
    assert(module_runtime_retired("invalid", "1.0.0"));
    assert(module_runtime_package_restart("invalid", "1.0.0", argv[1],
                                         MODULE_ROUTE_INSTALLED));
    if (spec != NULL) {
        const char *paths[] = {argv[2]};
        const cmd_spec_t *specs[] = {spec};
        assert(module_runtime_prepare_exact(&change, "invalid", "1.0.0", paths,
                                            specs, 1, MODULE_ROUTE_INSTALLED) == 1);
    }
    assert(link(argv[2], argv[3]) == 0);
    size_t before = calls;
    assert(module_runtime_inspect_quiet(NULL, argv[2]) == NULL);
    assert(module_runtime_inspect_quiet(NULL, argv[3]) == NULL);
    char alias[128];
    snprintf(alias, sizeof(alias), "/proc/self/fd/%d/other.so", fd);
    assert(module_runtime_inspect_quiet(NULL, alias) == NULL);
    assert(calls == before);
    assert(close(fd) == 0);
    puts("failed-inspection retirement checks passed");
    return 0;
}
'''


class ModuleObservations(unittest.TestCase):
    def test_failed_inspection_retirement_blocks_paths_and_physical_aliases(self):
        self.retirement_case(True)

    def test_valid_inspection_retirement_blocks_republication(self):
        self.retirement_case(False)

    def retirement_case(self, invalid):
        with tempfile.TemporaryDirectory(prefix='retirement-') as tmp:
            base = Path(tmp)
            release = base / 'invalid-1.0.0'
            release.mkdir(mode=0o700)
            source = base / 'fixture.c'
            source.write_text(FIXTURE)
            library = release / 'invalid.so'
            subprocess.run(['cc', '-std=c17', '-shared', '-fPIC', '-Isrc',
                *FLAGS, *(['-DINVALID'] if invalid else []),
                str(source), '-o', str(library)],
                cwd=ROOT, check=True)
            shutil.copy2(library, release / 'other.so')
            driver = base / 'driver.c'
            driver.write_text(RETIRE_DRIVER)
            program = base / 'driver'
            subprocess.run(['cc', '-std=c17', '-Wall', '-Wextra', '-Werror',
                '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                '-Isrc', *FLAGS, *(['-no-pie'] if FLAGS else []), str(driver),
                'src/module_runtime.c', '-ldl', '-Wl,--wrap=dlopen',
                '-o', str(program)], cwd=ROOT, check=True)
            result = subprocess.run([str(program), str(release), str(library),
                str(base / 'outside-alias.so'), *(['invalid'] if invalid else [])],
                capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout,
                             b'failed-inspection retirement checks passed\n')
            self.assertEqual(result.stderr, b'')

    def test_failed_inspections_stay_in_retained_path_inventory(self):
        with tempfile.TemporaryDirectory(prefix='observations-') as tmp:
            base = Path(tmp)
            source = base / 'fixture.c'
            source.write_text(FIXTURE)
            libraries = []
            for name, defines in [('valid', []), ('missing', ['-DMISSING']),
                                  ('invalid', ['-DINVALID'])]:
                output = base / (name + '.so')
                subprocess.run(['cc', '-std=c17', '-shared', '-fPIC',
                                '-Isrc', *FLAGS, *defines, str(source),
                                '-o', str(output)], cwd=ROOT, check=True)
                libraries.append(str(output))
            driver = base / 'driver.c'
            driver.write_text(DRIVER)
            program = base / 'driver'
            subprocess.run(['cc', '-std=c17', '-Wall', '-Wextra',
                            '-ffunction-sections', '-fdata-sections',
                            '-Wl,--gc-sections', '-Isrc', *FLAGS,
                            *(['-no-pie'] if FLAGS else []), str(driver),
                            'src/module_runtime.c', '-ldl',
                            '-Wl,--wrap=dlopen', '-o', str(program)],
                           cwd=ROOT, check=True)
            result = subprocess.run([str(program), *libraries,
                                     str(base / 'absent.so')],
                                    capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout,
                             b'retained observation checks passed\n')
            self.assertEqual(result.stderr, b'')


if __name__ == '__main__':
    unittest.main()
