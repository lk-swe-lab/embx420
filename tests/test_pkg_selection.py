# Summary: Test exact selection of installed native releases.
# Purpose: Check persistent and live changes in private fixtures.

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import test_empty_host


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build'
PACKAGE = BUILD / 'compat-packages-abi-v1/hello-0.2.0'


class ExactSelection(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='exact-', dir=BUILD)
        self.addCleanup(tmp.cleanup)
        self.fixture = Path(tmp.name)
        self.home = self.fixture / 'home'
        self.home.mkdir(mode=0o700)
        self.env = dict(os.environ, HOME=str(self.home), LC_ALL='C')
        self.store = self.home / '.mysh/pkgs'
        self.active = self.store / '.active'

    def install(self, source, name, version):
        result = subprocess.run(
            [BUILD / 'pkg-tests/native', 'install', source], env=self.env,
            capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stderr, '')
        self.assertEqual(result.stdout, f'installed {name} {version} '
                         f'{self.store}/{name}-{version}\n')

    def install_pair(self):
        other = self.fixture / 'other'
        shutil.copytree(PACKAGE, other)
        for name in ('pkg.json', 'metadata/commands.json'):
            path = other / name
            data = json.loads(path.read_bytes())
            data['version'] = '0.3.0'
            path.write_text(json.dumps(data), encoding='utf-8')
        self.install(PACKAGE, 'hello', '0.2.0')
        self.install(other, 'hello', '0.3.0')
        self.assertFalse(self.active.exists(), 'install-only selected a release')

    def run_driver(self, *args, expected='', error_contains=None):
        result = subprocess.run([BUILD / 'pkg-tests/selection', *args],
                                env=self.env, capture_output=True, text=True,
                                timeout=10)
        self.assertEqual(result.returncode, 0, result)
        if error_contains is None:
            self.assertEqual(result.stderr, '')
        else:
            self.assertIn(error_contains, result.stderr)
        self.assertEqual(result.stdout, expected)

    def check_selection(self, expected):
        entries = {p.name: p.read_bytes() for p in self.active.iterdir()}
        self.assertEqual(entries, {'hello': expected} if expected else {})

    def test_activate_requested_release_without_loading_pkg(self):
        self.install_pair()
        self.run_driver(expected='Hello, world!\n')
        self.check_selection(b'0.2.0')

    def test_cli_install_commits_prepared_route_without_final_reopen(self):
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        self.env['AISHELL_TEST_SOURCE'] = str(PACKAGE)
        self.env['AISHELL_TEST_REJECT_OPEN'] = '/hello-0.2.0/lib/hello.so'
        self.run_driver('install-prepared', expected='Installed hello 0.2.0\n')
        self.check_selection(None)
        self.assertTrue((self.store / 'hello-0.2.0/lib/hello.so').is_file())

    def test_cli_reselect_after_typed_deactivation_restores_route(self):
        self.install_pair()
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        self.run_driver('mixed', expected='Selected hello 0.2.0\n'
                        'Selected hello 0.2.0\nHello, world!\n')
        self.check_selection(b'0.2.0')

    def test_cli_can_remove_pending_replacement_and_hide_old_route(self):
        self.install_pair()
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        self.run_driver(
            'mixed-pending', expected='Selected hello 0.3.0\n'
            'Removed hello (deactivated; immutable versions retained)\n',
            error_contains='hello selection changed; restart required')
        self.check_selection(None)
        self.assertTrue((self.store / 'hello-0.2.0').is_dir())
        self.assertTrue((self.store / 'hello-0.3.0').is_dir())

    def test_temp_selection_name_is_outside_package_namespace(self):
        self.install_pair()
        self.run_driver('temp-namespace')
        self.check_selection(b'0.2.0')

    def test_repeated_validation_does_not_exhaust_loader_slots(self):
        self.install_pair()
        self.run_driver('repeat')
        self.check_selection(b'0.2.0')

    def test_known_restart_does_not_open_replacement(self):
        self.install_pair()
        self.run_driver('restart-no-open')
        self.check_selection(b'0.2.0')

    def test_catalog_cannot_claim_same_version_installed_route(self):
        entry = test_empty_host.EmptyHost.bundle(self, 'sample', ('alpha',))
        self.install(self.home / entry['path'], 'sample', '1.0.0')
        catalog = test_empty_host.EmptyHost.catalog(self, [entry])
        self.env['AISHELL_CATALOG'] = str(catalog)
        self.run_driver('installed-origin', error_contains='cannot load bundle')
        self.assertEqual((self.active / 'sample').read_bytes(), b'1.0.0')

    def shared_route_fixture(self):
        entry = test_empty_host.EmptyHost.bundle(self, 'sample', ('alpha',))
        self.install(self.home / entry['path'], 'sample', '1.0.0')
        catalog = self.store / 'catalog.json'
        # Copy only the pkg fixture; sample is already the installed payload.
        standard = Path(os.environ['AISHELL_TEST_CATALOG'])
        entries = json.loads(standard.read_bytes())['packages']
        pkg = next(p for p in entries if p['name'] == 'pkg')
        shutil.copytree(standard.parent / pkg['path'], self.store / pkg['path'])
        catalog.write_text(json.dumps({'schema_version': 1,
                                       'packages': [pkg, entry]}))
        self.env['AISHELL_CATALOG'] = str(catalog)
        self.active.mkdir(mode=0o700)
        selection = self.active / 'sample'
        selection.write_bytes(b'1.0.0')
        selection.chmod(0o600)
        return selection

    def test_catalog_first_with_shared_path_stays_catalog_owned(self):
        selection = self.shared_route_fixture()
        inode = selection.stat().st_ino
        self.run_driver('catalog-origin')
        self.assertEqual(selection.read_bytes(), b'1.0.0')
        self.assertEqual(selection.stat().st_ino, inode)

    def test_cli_remove_with_shared_path_leaves_catalog_route_visible(self):
        selection = self.shared_route_fixture()
        self.run_driver('catalog-remove', expected='Removed sample '
                        '(deactivated; immutable versions retained)\n')
        self.assertFalse(selection.exists())

    def test_install_first_with_shared_path_stays_installed_owned(self):
        selection = self.shared_route_fixture()
        self.run_driver('installed-origin', error_contains='cannot load bundle')
        self.assertEqual(selection.read_bytes(), b'1.0.0')

    def test_invalid_request_does_not_create_store(self):
        self.run_driver('invalid')
        self.assertFalse(self.store.exists())

    def test_missing_release_does_not_fall_back(self):
        self.install_pair()
        self.run_driver('missing')
        self.assertFalse(self.active.exists())

    def test_conflict_on_second_command_publishes_neither(self):
        entry = test_empty_host.EmptyHost.bundle(
            self, 'sample', ('alpha', 'omega'))
        self.install(self.home / entry['path'], 'sample', '1.0.0')
        self.run_driver('conflict')
        self.assertFalse(self.active.exists())

    def test_catalog_identity_is_not_installed_provenance(self):
        entry = test_empty_host.EmptyHost.bundle(self, 'sample', ('alpha',))
        self.install(self.home / entry['path'], 'sample', '1.0.0')
        catalog = test_empty_host.EmptyHost.catalog(self, [entry])
        self.env['AISHELL_CATALOG'] = str(catalog)
        self.active.mkdir(mode=0o700)
        selection = self.active / 'sample'
        selection.write_bytes(b'1.0.0')
        selection.chmod(0o600)
        inode = selection.stat().st_ino
        self.run_driver('catalog-origin')
        self.assertEqual(selection.read_bytes(), b'1.0.0')
        self.assertEqual(selection.stat().st_ino, inode)

    def test_failed_publication_preserves_existing_selection(self):
        self.install_pair()
        self.active.mkdir(mode=0o700)
        selection = self.active / 'hello'
        selection.write_bytes(b'0.3.0')
        selection.chmod(0o600)
        old = selection.stat()
        self.run_driver('publication')
        self.check_selection(b'0.3.0')
        self.assertEqual(selection.stat().st_ino, old.st_ino)
        self.assertEqual(selection.stat().st_ctime_ns, old.st_ctime_ns)

    def test_cleanup_failure_reports_committed_state(self):
        self.install_pair()
        self.run_driver('cleanup')
        self.check_selection(b'0.2.0')

    def test_deactivate_hides_routes_and_retains_mapped_payload(self):
        self.install_pair()

        def payloads():
            return {p: (p.stat().st_ino, p.stat().st_ctime_ns, p.read_bytes())
                    for p in self.store.glob('hello-*/**/*') if p.is_file()}

        before = payloads()
        self.assertTrue(before)
        self.run_driver('deactivate', expected='Hello, world!\n')
        self.check_selection(None)
        self.assertEqual(payloads(), before)

    def test_wrong_version_does_not_hide_live_route(self):
        self.install_pair()
        self.run_driver('wrong-version')
        self.check_selection(b'0.2.0')

    def test_pending_version_and_different_live_version_are_preserved(self):
        self.install_pair()
        self.run_driver('pending')
        self.check_selection(b'0.3.0')

    def test_same_release_can_be_reactivated(self):
        self.install_pair()
        self.run_driver('reactivate')
        self.check_selection(b'0.2.0')

    def test_replacement_requires_restart_even_after_hiding(self):
        for mode, expected in (('restart-visible', b'0.2.0'),
                               ('restart-hidden', None)):
            with self.subTest(mode=mode):
                if not self.store.exists():
                    self.install_pair()
                self.run_driver(mode)
                self.check_selection(expected)


if __name__ == '__main__':
    unittest.main()
