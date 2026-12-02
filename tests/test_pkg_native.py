"""Test native store operations and first CLI selection after install-only."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import test_shared_package as shared


class NativeStore(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='native-store-')
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name) / 'home'
        self.home.mkdir(mode=0o700)
        self.root = self.home / '.mysh/pkgs'
        self.source = Path(tmp.name) / 'source'
        shutil.copytree(shared.PACKAGE, self.source)

    def run_api(self, *argv):
        result = subprocess.run([shared.ROOT / 'build/pkg-tests/native', *argv],
                                env=dict(os.environ, HOME=str(self.home)),
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stderr, '')
        return result.stdout

    def run_cli(self, *argv, data=None):
        return subprocess.run([shared.PROGRAM, *argv], input=data,
                              env=dict(os.environ, HOME=str(self.home)),
                              capture_output=True, text=True, timeout=10)

    def store_with_release(self):
        self.root.parent.mkdir(mode=0o700)
        self.root.mkdir(mode=0o700)
        (self.root / '.lock').touch(mode=0o600)
        release = self.root / 'hello-0.2.0'
        shutil.copytree(self.source, release)
        for path in [release, *release.rglob('*')]:
            path.chmod(0o700 if path.is_dir() else 0o600)
        return release

    def test_lookup_reads_exact_release_without_falling_back(self):
        release = self.store_with_release()
        self.assertEqual(self.run_api('lookup', 'hello', '0.2.0'),
                         f'found hello 0.2.0 {release}\n')
        active = self.root / '.active'
        active.mkdir(mode=0o700)
        selection = active / 'hello'
        selection.write_text('0.2.0')
        selection.chmod(0o600)
        self.assertEqual(self.run_api('lookup', 'hello', '0.2.0'),
                         f'found hello 0.2.0 {release}\n')
        self.assertEqual(self.run_api('lookup', 'hello', '0.3.0'), 'absent\n')
        release.rename(self.root / 'hello-0.3.0')
        self.assertEqual(self.run_api('lookup', 'hello', '0.3.0'), 'invalid\n')
        self.assertEqual(self.run_api('lookup', 'hello', '../0.2.0'),
                         'invalid\n')
        self.assertEqual(selection.read_text(), '0.2.0')

    def test_lookup_distinguishes_invalid_entries_from_absent_releases(self):
        self.store_with_release()
        wrong_type = self.root / 'hello-0.3.0'
        wrong_type.touch(mode=0o600)
        unsafe = self.root / 'hello-0.4.0'
        unsafe.mkdir(mode=0o700)
        unsafe.chmod(0o770)
        self.assertEqual(self.run_api('lookup', 'hello', '0.3.0'),
                         'invalid\n')
        self.assertEqual(self.run_api('lookup', 'hello', '0.4.0'),
                         'invalid\n')
        self.assertEqual(self.run_api('lookup', 'hello', '0.5.0'), 'absent\n')

    def test_lookup_rejects_malformed_manifest(self):
        release = self.store_with_release()
        (release / 'pkg.json').write_text('not JSON')
        self.assertEqual(self.run_api('lookup', 'hello', '0.2.0'),
                         'invalid\n')

    def test_lookup_reports_read_failure_and_clears_outputs(self):
        release = self.store_with_release()
        self.assertEqual(self.run_api('lookup-fail-read', 'hello', '0.2.0'),
                         'failed\n')
        self.assertEqual(self.run_api('lookup', 'hello', '0.2.0'),
                         f'found hello 0.2.0 {release}\n')

    def test_install_publishes_exact_release_without_loading_or_selecting(self):
        # Valid package data need not contain a loadable library at install time.
        (self.source / 'lib/hello.so').write_bytes(b'not a loadable library')
        release = self.root / 'hello-0.2.0'
        self.assertEqual(self.run_api('install', self.source),
                         f'installed hello 0.2.0 {release}\n')
        self.assertEqual(self.run_api('lookup', 'hello', '0.2.0'),
                         f'found hello 0.2.0 {release}\n')
        self.assertEqual({p.name for p in self.root.iterdir()},
                         {'.lock', release.name})
        for path in self.source.rglob('*'):
            if path.is_file():
                installed = release / path.relative_to(self.source)
                self.assertEqual(installed.read_bytes(), path.read_bytes())

    def test_install_preserves_existing_selection(self):
        self.store_with_release()
        active = self.root / '.active'
        active.mkdir(mode=0o700)
        selection = active / 'hello'
        selection.write_text('0.2.0')
        selection.chmod(0o600)
        before = selection.stat()
        for name in ('pkg.json', 'metadata/commands.json'):
            path = self.source / name
            data = json.loads(path.read_bytes())
            data['version'] = '0.3.0'
            path.write_text(json.dumps(data))
        release = self.root / 'hello-0.3.0'
        self.assertEqual(self.run_api('install', self.source),
                         f'installed hello 0.3.0 {release}\n')
        self.assertEqual(selection.read_text(), '0.2.0')
        self.assertEqual(selection.stat().st_ino, before.st_ino)
        self.assertEqual(selection.stat().st_ctime_ns, before.st_ctime_ns)
        self.assertEqual(list(active.iterdir()), [selection])

    def test_first_use_selects_exact_release_after_install_only(self):
        release = self.root / 'hello-0.2.0'
        active = self.root / '.active'
        self.assertEqual(self.run_api('install', self.source),
                         f'installed hello 0.2.0 {release}\n')
        self.assertFalse(active.exists())
        self.assertEqual(self.run_cli('hello').returncode, 127)
        result = self.run_cli(data='pkg use hello 0.2.0\nhello\nexit\n')
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout, 'Selected hello 0.2.0\nHello, world!\n')
        self.assertEqual(result.stderr, '')
        self.assertEqual((active / 'hello').read_bytes(), b'0.2.0')
        self.assertEqual(active.stat().st_mode & 0o777, 0o700)

    def test_rejected_first_use_does_not_create_selection_directory(self):
        (self.source / 'lib/hello.so').write_bytes(b'not a loadable library')
        release = self.root / 'hello-0.2.0'
        self.assertEqual(self.run_api('install', self.source),
                         f'installed hello 0.2.0 {release}\n')
        for version in ('0.3.0', '0.2.0'):
            with self.subTest(version=version):
                result = self.run_cli('pkg', 'use', 'hello', version)
                self.assertEqual(result.returncode, 1, result)
                self.assertIn('selection rejected', result.stderr)
                self.assertFalse((self.root / '.active').exists())

    def test_install_ignores_invalid_active_entry(self):
        self.root.mkdir(parents=True, mode=0o700)
        self.root.parent.chmod(0o700)
        active = self.root / '.active'
        active.write_bytes(b'not a selection directory')
        release = self.root / 'hello-0.2.0'
        self.assertEqual(self.run_api('install', self.source),
                         f'installed hello 0.2.0 {release}\n')
        self.assertEqual(active.read_bytes(), b'not a selection directory')

    def test_duplicate_install_keeps_immutable_original(self):
        release = self.store_with_release()
        library = release / 'lib/hello.so'
        before = library.stat()
        original = library.read_bytes()
        (self.source / 'lib/hello.so').write_bytes(b'different release bytes')
        self.assertEqual(self.run_api('install', self.source), 'rejected\n')
        self.assertEqual(library.read_bytes(), original)
        self.assertEqual(library.stat().st_ino, before.st_ino)
        self.assertEqual(library.stat().st_ctime_ns, before.st_ctime_ns)
        self.assertEqual({p.name for p in self.root.iterdir()},
                         {'.lock', release.name})

    def test_invalid_source_leaves_store_absent(self):
        (self.source / 'pkg.json').write_text('not JSON')
        self.assertEqual(self.run_api('install', self.source), 'rejected\n')
        self.assertFalse(self.root.parent.exists())

    def test_source_containing_store_is_rejected_before_root_creation(self):
        # HOME can itself be a package directory, but its bytes must not change.
        shutil.copytree(self.source, self.home, dirs_exist_ok=True)
        before = self.home.stat().st_mtime_ns
        self.assertEqual(self.run_api('install', self.home), 'rejected\n')
        self.assertFalse(self.root.parent.exists())
        self.assertEqual(self.home.stat().st_mtime_ns, before)


if __name__ == '__main__':
    unittest.main()
