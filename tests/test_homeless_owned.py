"""Exercise owned native removal with HOME truly absent."""
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell'))
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG'])


def inventory(root):
    paths = [root, *sorted(root.rglob('*'))]
    return {str(p.relative_to(root)): (p.lstat().st_mode, p.lstat().st_ino,
            p.lstat().st_mtime_ns, p.lstat().st_ctime_ns,
            hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else None)
            for p in paths}


class HomelessOwnedTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.parent = Path(self.temporary.name)
        self.env = {'TMPDIR': str(self.parent)}
        self.command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG)]

    def test_production_host_lists_exact_home_less_environment(self):
        for args, expected in [([], ('TMPDIR=' + str(self.parent) + '\n').encode()),
                               (['--json'], None)]:
            result = subprocess.run([*self.command, '--load', 'env', 'env', *args],
                                    env=self.env, capture_output=True, timeout=5)
            self.assertEqual((result.returncode, result.stderr), (0, b''))
            if expected is None:
                self.assertEqual(json.loads(result.stdout), {'env': self.env})
            else:
                self.assertEqual(result.stdout, expected)
            self.assertEqual(list(self.parent.iterdir()), [])

    def test_blank_launch_creates_no_private_store(self):
        result = subprocess.run([*self.command, '--loaded-json'], env=self.env,
                                capture_output=True, timeout=5)
        self.assertEqual((result.returncode, result.stderr), (0, b''))
        self.assertEqual(json.loads(result.stdout)['packages'], [])
        self.assertEqual(list(self.parent.iterdir()), [])

    def test_home_less_owned_removal_and_mapping_lifetime(self):
        before = inventory(CATALOG.parent)
        packages = json.loads(CATALOG.read_text())['packages']
        version = next(p['version'] for p in packages if p['name'] == 'ls')
        child = subprocess.Popen([*self.command, '--load', 'all'], env=self.env,
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE)
        try:
            child.stdin.write(('pkg remove ls ' + version + '\n'
                               'pkg loaded --json\necho checkpoint\n').encode())
            child.stdin.flush()
            shown = bytearray()
            while b'checkpoint\n' not in shown:
                ready, _, _ = select.select([child.stdout], [], [], 10)
                self.assertTrue(ready, shown)
                data = os.read(child.stdout.fileno(), 65536)
                self.assertTrue(data, shown)
                shown.extend(data)
            lines = shown.splitlines()
            self.assertEqual(lines[0], ('Removed ls ' + version).encode())
            remaining = json.loads(lines[1])['packages']
            self.assertEqual(len(remaining), len(packages) - 1)
            self.assertNotIn('ls', [p['name'] for p in remaining])
            stores = list(self.parent.glob('.aishell-*'))
            self.assertEqual(len(stores), 1)
            store = stores[0]
            self.assertEqual(store.stat().st_mode & 0o777, 0o700)
            self.assertFalse((store / ('ls-' + version)).exists())
            self.assertFalse((store / '.active/ls').exists())
            self.assertFalse(list(store.glob('.removed-*')))
            self.assertTrue((store / ('env-' + version)).is_dir())
            self.assertTrue((store / ('echo-' + version)).is_dir())
            self.assertIn('/lib/ls.so (deleted)',
                          Path('/proc', str(child.pid), 'maps').read_text())
            out, err = child.communicate(b'env --json\nls\n', timeout=5)
            self.assertEqual(child.returncode, 127)
            self.assertEqual(json.loads(out), {'env': self.env})
            self.assertIn(b'ls: unknown command', err)
            self.assertEqual(list(self.parent.iterdir()), [])
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
        self.assertEqual(inventory(CATALOG.parent), before)


if __name__ == '__main__':
    unittest.main()
