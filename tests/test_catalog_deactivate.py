"""Check reversible deactivation of an explicitly selected catalog route."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell'))


def inventory(root):
    return {str(p.relative_to(root)): (p.stat().st_mode,
            hashlib.sha256(p.read_bytes()).hexdigest())
            for p in root.rglob('*') if p.is_file()}


class CatalogDeactivate(unittest.TestCase):
    def test_remove_hides_catalog_route_and_retains_catalog_bytes(self):
        before = inventory(CATALOG.parent)
        with tempfile.TemporaryDirectory(prefix='catalog-hide-') as tmp:
            home = Path(tmp) / 'home'
            home.mkdir(mode=0o700)
            env = {'HOME': str(home), 'PATH': '/usr/bin:/bin',
                   'LC_ALL': 'C', 'TMPDIR': tmp}
            result = subprocess.run([str(PROGRAM), '--no-mcp', '--catalog',
                str(CATALOG), '--load', 'pkg', '--load', 'ls', '--load', 'help'],
                input=b'pkg remove ls\npkg loaded --json\nhelp --json\nls\n',
                capture_output=True, env=env, cwd=tmp, timeout=10)
            self.assertEqual(result.returncode, 127, result)
            lines = result.stdout.splitlines()
            self.assertEqual(lines[0], b'Removed ls (deactivated; immutable '
                                      b'versions retained)')
            self.assertNotIn('ls', [row['name'] for row in
                                   json.loads(lines[1])['packages']])
            self.assertNotIn('ls', [row['name'] for row in
                                   json.loads(lines[2])['commands']])
            self.assertIn(b'ls: unknown command', result.stderr)
            store = home / '.mysh/pkgs'
            self.assertTrue(any(store.glob('ls-*')))
            self.assertFalse((store / '.active/ls').exists())
        self.assertEqual(inventory(CATALOG.parent), before)


if __name__ == '__main__':
    unittest.main()
