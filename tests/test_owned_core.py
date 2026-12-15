"""Summary: Test the shared owned install and typed removal boundary.
Purpose: Check commit truth with real private files and syscall faults.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FLAGS = os.environ.get('AISHELL_OBSERVATION_FLAGS', '').split()
DRIVER = r'''
#define _GNU_SOURCE
#include "pkg_native.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/xattr.h>
#include <unistd.h>
extern pkg_native_install_status pkg_native_install_owned_fd(
    int, pkg_native_release *, FILE *) __attribute__((weak));
extern pkg_remove_result pkg_native_uninstall(const char *, const char *,
    int (*)(int), FILE *, pkg_remove_policy,
    const pkg_native_remove_hooks *) __attribute__((weak));
static int phase, detached, cleaned;
static const char *mode;
int __real_renameat2(int, const char *, int, const char *, unsigned int);
int __real_unlinkat(int, const char *, int);
int __real_close(int);
int __wrap_renameat2(int a, const char *b, int c, const char *d, unsigned int f)
{
    if (phase && !strcmp(mode, "detach")) { errno = EIO; return -1; }
    int result = __real_renameat2(a, b, c, d, f);
    if (phase && !result) detached = 1;
    return result;
}
int __wrap_unlinkat(int fd, const char *leaf, int flags)
{
    if (phase && !strcmp(mode, "cleanup") && !strcmp(leaf, "hello.md")) {
        errno = EIO; return -1;
    }
    int result = __real_unlinkat(fd, leaf, flags);
    if (phase && !result && flags == AT_REMOVEDIR &&
        !strncmp(leaf, ".removed-", 9)) cleaned = 1;
    return result;
}
int __wrap_close(int fd)
{
    int result = __real_close(fd);
    if (cleaned && !strcmp(mode, "close")) {
        cleaned = 0; errno = EIO; return -1;
    }
    return result;
}
static int protect(int fd) { (void)fd; return !strcmp(mode, "catalog"); }
int main(int argc, char **argv)
{
    assert(argc == 3);
    assert(pkg_native_install_owned_fd && "owned pinned-FD install missing");
    assert(pkg_native_uninstall && "typed exact uninstall missing");
    mode = argv[2];
    int source = pkg_dir_open(argv[1]);
    assert(source >= 0);
    pkg_native_release release;
    assert(pkg_native_install_owned_fd(source, &release, stderr) ==
           PKG_NATIVE_INSTALLED);
    assert(close(source) == 0);
    int payload = pkg_dir_open(release.path);
    assert(payload >= 0);
    unsigned char stamp[32];
    assert(fgetxattr(payload, "user.aishell.owned-v3", stamp, sizeof(stamp)) == 32);
    assert(close(payload) == 0);
    pkg_root root;
    assert(pkg_root_open_existing(&root) == 0);
    int active = pkg_child_dir(root.root, ".active", 1, 1);
    assert(active >= 0);
    if (!strcmp(mode, "active") || !strcmp(mode, "selected")) {
        int fd = openat(active, "hello", O_WRONLY|O_CREAT|O_EXCL, 0600);
        assert(fd >= 0 && write(fd, "0.2.0", 5) == 5 && close(fd) == 0);
    }
    if (!strcmp(mode, "unsafe"))
        assert(symlinkat("/does-not-exist", active, "hello") == 0);
    assert(close(active) == 0 && pkg_root_close(&root) == 0);
    phase = 1;
    pkg_remove_result result = pkg_native_uninstall("hello",
        !strcmp(mode, "missing") ? "0.3.0" : "0.2.0", protect, NULL,
        !strcmp(mode, "active") ? PKG_REMOVE_INACTIVE : PKG_REMOVE_DEACTIVATE,
        NULL);
    if (!strcmp(mode, "ok") || !strcmp(mode, "selected")) {
        assert(result.status == PKG_REMOVE_OK && result.committed &&
               !result.cleanup_pending && detached && cleaned);
    } else if (!strcmp(mode, "cleanup")) {
        assert(result.status == PKG_REMOVE_COMMITTED_WITH_ERROR &&
               result.committed && result.cleanup_pending && detached &&
               !cleaned && !strncmp(result.residue, ".removed-", 9));
    } else if (!strcmp(mode, "close")) {
        assert(result.status == PKG_REMOVE_COMMITTED_WITH_ERROR &&
               result.committed && !result.cleanup_pending && detached &&
               result.residue[0] == '\0');
    } else {
        pkg_remove_status expected = !strcmp(mode, "active") ? PKG_REMOVE_ACTIVE :
            !strcmp(mode, "missing") ? PKG_REMOVE_NOT_FOUND :
            !strcmp(mode, "detach") ? PKG_REMOVE_IO_ERROR : PKG_REMOVE_REJECTED;
        assert(result.status == expected && !result.committed &&
               !result.cleanup_pending && !detached && result.residue[0] == '\0');
    }
    puts("typed owned core checks passed");
    return 0;
}
'''


HOST_DRIVER = r'''
#include "host_pkg_selection.h"
#include "module_runtime.h"
#include <assert.h>
#include <unistd.h>
extern pkg_owned_install_result host_pkg_install_owned_fd(int)
    __attribute__((weak));
int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(host_pkg_install_owned_fd && "guarded host owned-FD install missing");
    int source = pkg_dir_open(argv[1]);
    assert(source >= 0);
    pkg_owned_install_result first = host_pkg_install_owned_fd(source);
    assert(first.status == PKG_NATIVE_INSTALLED && !first.restart_required);
    assert(first.release.path[0] && access(first.release.path, F_OK) == 0);
    pkg_remove_result removed = host_pkg_uninstall_exact(
        (pkg_selection_request){"hello", "0.2.0"}, PKG_REMOVE_INACTIVE);
    assert(removed.status == PKG_REMOVE_OK && removed.committed &&
           removed.restart_required && !removed.cleanup_pending);
    assert(module_runtime_retired("hello", "0.2.0"));
    pkg_owned_install_result again = host_pkg_install_owned_fd(source);
    assert(again.status == PKG_NATIVE_REJECTED && again.restart_required &&
           !again.release.path[0]);
    assert(access(first.release.path, F_OK) == -1);
    assert(close(source) == 0);
    return 0;
}
'''


class OwnedCore(unittest.TestCase):
    def test_host_owned_install_refuses_retired_identity_before_publication(self):
        with tempfile.TemporaryDirectory(prefix='owned-host-') as tmp:
            base = Path(tmp)
            home = base / 'home'
            home.mkdir(mode=0o700)
            driver = base / 'driver.c'
            driver.write_text(HOST_DRIVER)
            program = base / 'driver'
            sources = ['module_runtime', 'host_pkg_selection', 'host_catalog',
                       'pkg_selection_core', 'pkg_native', 'pkg_inventory',
                       'pkg_store', 'pkg_fs', 'pkg_json', 'pkg_schema',
                       'module_usage', 'cmd_metadata']
            subprocess.run(['cc', '-std=c17', '-Wall', '-Wextra', '-Werror',
                '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                '-Isrc', '-Ibuild/module-deps/argtable3/include', *FLAGS,
                *(['-no-pie'] if FLAGS else []), str(driver),
                *['src/' + name + '.c' for name in sources], '-ldl', '-lcrypto',
                '-Lbuild/module-deps/argtable3/lib', '-largtable3', '-lm',
                '-o', str(program)], cwd=ROOT, check=True)
            result = subprocess.run([str(program),
                str(ROOT / 'build/compat-packages-abi-v1/hello-0.2.0')],
                env=dict(os.environ, HOME=str(home)), capture_output=True,
                timeout=10)
            self.assertEqual((result.returncode, result.stdout, result.stderr),
                             (0, b'', b''), result)


    def test_shared_install_and_typed_remove_outcomes(self):
        with tempfile.TemporaryDirectory(prefix='owned-core-') as tmp:
            base = Path(tmp)
            driver = base / 'driver.c'
            driver.write_text(DRIVER)
            program = base / 'driver'
            subprocess.run(['cc', '-std=c17', '-Wall', '-Wextra', '-Werror',
                '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                '-Isrc', *FLAGS, *(['-no-pie'] if FLAGS else []), str(driver),
                'src/pkg_native.c', 'src/pkg_inventory.c', 'src/pkg_store.c',
                'src/pkg_fs.c', 'src/pkg_json.c', 'src/pkg_schema.c', '-lcrypto',
                '-Wl,--wrap=renameat2,--wrap=unlinkat,--wrap=close',
                '-o', str(program)], cwd=ROOT, check=True)
            for mode in ('ok', 'selected', 'active', 'missing', 'catalog',
                         'unsafe', 'detach', 'cleanup', 'close'):
                with self.subTest(mode=mode):
                    home = base / mode
                    home.mkdir(mode=0o700)
                    env = dict(os.environ, HOME=str(home))
                    result = subprocess.run([str(program),
                        str(ROOT / 'build/compat-packages-abi-v1/hello-0.2.0'),
                        mode], capture_output=True, env=env, timeout=10)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(result.stdout,
                                     b'typed owned core checks passed\n')
                    self.assertEqual(result.stderr, b'')


if __name__ == '__main__':
    unittest.main()
