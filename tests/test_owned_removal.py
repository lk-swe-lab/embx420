"""Summary: Exercise owned startup copies and exact removal.
Purpose: Keep source catalogs separate from managed, callable releases.
"""
import hashlib
import json
import os
from pathlib import Path
import select
import shutil
import time
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell'))
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
VERSION = json.loads(CATALOG.read_text())['packages'][0]['version']


def inventory(root):
    return {str(p.relative_to(root)): (p.stat().st_mode,
            hashlib.sha256(p.read_bytes()).hexdigest())
            for p in root.rglob('*') if p.is_file()}


class OwnedRemoval(unittest.TestCase):
    def test_exact_remove_deletes_owned_files_and_keeps_other_commands(self):
        before = inventory(CATALOG.parent)
        with tempfile.TemporaryDirectory(prefix='owned-remove-') as tmp:
            home = Path(tmp) / 'home'
            home.mkdir(mode=0o700)
            env = {'HOME': str(home), 'PATH': '/usr/bin:/bin',
                   'LC_ALL': 'C', 'TMPDIR': tmp}
            result = subprocess.run([str(PROGRAM), '--no-mcp', '--catalog',
                str(CATALOG), '--load', 'all'], input=(
                'pkg remove ls ' + VERSION + '\npkg loaded --json\n'
                'echo still-working\nls\n').encode(),
                capture_output=True, env=env, cwd=tmp, timeout=15)
            self.assertIn(('Removed ls ' + VERSION + '\n').encode(),
                          result.stdout, result)
            self.assertEqual(result.returncode, 127, result)
            self.assertIn(b'ls: unknown command', result.stderr)
            self.assertIn(b'still-working\n', result.stdout)
            release = home / '.mysh/pkgs' / ('ls-' + VERSION)
            self.assertFalse(release.exists(), 'owned ls files remain')
            self.assertTrue((release.parent / ('echo-' + VERSION)).is_dir())
            self.assertFalse((release.parent / '.active/ls').exists())
            rows = json.loads(result.stdout.splitlines()[1])['packages']
            self.assertNotIn('ls', [row['name'] for row in rows])
            self.assertEqual(len(rows), len(json.loads(CATALOG.read_text())['packages']) - 1)
        self.assertEqual(inventory(CATALOG.parent), before)

    def test_owned_unlink_retains_native_mapping_until_exit(self):
        with tempfile.TemporaryDirectory(prefix='owned-mapped-') as tmp:
            home = Path(tmp) / 'home'
            home.mkdir(mode=0o700)
            env = {'HOME': str(home), 'PATH': '/usr/bin:/bin',
                   'LC_ALL': 'C', 'TMPDIR': tmp}
            command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
                       '--load', 'pkg', '--load', 'ls', '--load', 'echo']
            with subprocess.Popen(command, stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    cwd=tmp, env=env) as child:
                try:
                    child.stdin.write(('pkg remove ls ' + VERSION +
                                       '\necho checkpoint\n').encode())
                    child.stdin.flush()
                    shown = bytearray()
                    deadline = time.monotonic() + 10
                    while b'checkpoint\n' not in shown:
                        ready, _, _ = select.select([child.stdout], [], [],
                            max(0, deadline - time.monotonic()))
                        self.assertTrue(ready, shown)
                        data = os.read(child.stdout.fileno(), 65536)
                        self.assertTrue(data, shown)
                        shown.extend(data)
                    self.assertFalse((home / '.mysh/pkgs' /
                                      ('ls-' + VERSION)).exists())
                    mappings = Path('/proc', str(child.pid), 'maps').read_text()
                    self.assertIn('/lib/ls.so (deleted)', mappings)
                    child.stdin.close()
                    child.stdin = None
                    out, err = child.communicate(timeout=5)
                    self.assertEqual((child.returncode, out, err), (0, b'', b''))
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait(timeout=5)

    def test_retired_release_cannot_be_reinstalled_until_new_process(self):
        with tempfile.TemporaryDirectory(prefix='owned-restart-') as tmp:
            home = Path(tmp) / 'home'
            home.mkdir(mode=0o700)
            env = {'HOME': str(home), 'PATH': '/usr/bin:/bin',
                   'LC_ALL': 'C', 'TMPDIR': tmp}
            command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG)]
            source = CATALOG.parent / ('ls-' + VERSION)
            result = subprocess.run([*command, '--load', 'pkg', '--load', 'ls'],
                input=('pkg remove ls ' + VERSION + '\npkg install ' +
                       str(source) + '\n').encode(),
                capture_output=True, env=env, cwd=tmp, timeout=15)
            self.assertNotEqual(result.returncode, 0, result)
            self.assertIn(b'restart required', result.stderr)
            release = home / '.mysh/pkgs' / ('ls-' + VERSION)
            self.assertFalse(release.exists(), 'retired release was republished')
            again = subprocess.run([*command, '--load', 'all', 'ls', '--help'],
                capture_output=True, env=env, cwd=tmp, timeout=15)
            self.assertEqual(again.returncode, 0, again)
            self.assertTrue(release.is_dir())

    def test_same_version_changed_catalog_does_not_reuse_installed_bytes(self):
        with tempfile.TemporaryDirectory(prefix='owned-source-') as tmp:
            home = Path(tmp) / 'home'
            home.mkdir(mode=0o700)
            env = {'HOME': str(home), 'PATH': '/usr/bin:/bin',
                   'LC_ALL': 'C', 'TMPDIR': tmp}
            command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
                       '--load', 'ls', 'ls', '--help']
            result = subprocess.run(command, capture_output=True, env=env,
                                    cwd=tmp, timeout=10)
            self.assertEqual(result.returncode, 0, result)
            before = inventory(home / '.mysh/pkgs')
            other = Path(tmp) / 'other-catalog'
            shutil.copytree(CATALOG.parent, other)
            payload = other / ('ls-' + VERSION) / 'lib/ls.so'
            payload.write_bytes(payload.read_bytes() + b'\0')
            command[3] = str(other / 'catalog.json')
            result = subprocess.run(command, capture_output=True, env=env,
                                    cwd=tmp, timeout=10)
            self.assertNotEqual(result.returncode, 0, result)
            self.assertEqual(inventory(home / '.mysh/pkgs'), before)

    def test_startup_materializes_owned_copy(self):
        before = inventory(CATALOG.parent)
        with tempfile.TemporaryDirectory(prefix='owned-') as tmp:
            home = Path(tmp) / 'home'
            home.mkdir(mode=0o700)
            env = {'HOME': str(home), 'PATH': '/usr/bin:/bin',
                   'LC_ALL': 'C', 'TMPDIR': tmp}
            result = subprocess.run([str(PROGRAM), '--no-mcp', '--catalog',
                str(CATALOG), '--load', 'ls', 'ls', '--help'],
                capture_output=True, env=env, cwd=tmp, timeout=10)
            self.assertEqual(result.returncode, 0, result)
            release = home / '.mysh/pkgs' / ('ls-' + VERSION)
            self.assertTrue(release.is_dir(), 'startup did not install ls')
            self.assertEqual((release / 'lib/ls.so').read_bytes(),
                (CATALOG.parent / ('ls-' + VERSION) / 'lib/ls.so').read_bytes())
        self.assertEqual(inventory(CATALOG.parent), before)


if __name__ == '__main__':
    unittest.main()
