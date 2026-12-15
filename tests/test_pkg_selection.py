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
        return result

    def check_selection(self, expected):
        entries = {p.name: p.read_bytes() for p in self.active.iterdir()}
        wanted = {'hello': expected} if expected else {}
        if 'pkg' in entries:
            catalog = json.loads(Path(os.environ['AISHELL_TEST_CATALOG']).read_text())
            version = next(p['version'] for p in catalog['packages']
                           if p['name'] == 'pkg')
            wanted['pkg'] = version.encode()
        self.assertEqual(entries, wanted)

    def run_pkg(self, *args, status=0, catalog=None):
        result = subprocess.run(
            [BUILD / 'aishell', '--no-mcp', '--catalog',
             catalog or os.environ['AISHELL_TEST_CATALOG'],
             '--load', 'pkg', 'pkg', *args],
            cwd=self.fixture, env=self.env, capture_output=True, text=True,
            timeout=10)
        self.assertEqual(result.returncode, status, result)
        return result

    def test_info_reports_owned_paths_for_each_installed_release(self):
        self.run_pkg('install', str(PACKAGE))
        other = self.fixture / 'other-source'
        shutil.copytree(PACKAGE, other)
        extra = 'share/note.txt'
        (other / extra).parent.mkdir(mode=0o700)
        (other / extra).write_text('Installed note\n', encoding='utf-8')
        (other / extra).chmod(0o644)
        for name in ('pkg.json', 'metadata/commands.json'):
            path = other / name
            data = json.loads(path.read_bytes())
            data['version'] = '0.3.0'
            if name == 'pkg.json':
                data['files'].append(extra)
            path.write_text(json.dumps(data), encoding='utf-8')
        self.run_pkg('install', str(other))
        (self.store / 'unowned.txt').write_text('Not a package file\n',
                                               encoding='utf-8')

        info = self.run_pkg('info', 'hello')
        self.assertEqual(info.stderr, '')
        details = ['Description: Print a greeting.', 'Commands: hello',
                   'Owned paths (relative to package):', '  pkg.json',
                   '  docs/hello.md', '  lib/hello.so',
                   '  metadata/commands.json']
        retained = ['hello 0.2.0 retained', *details]
        active = ['hello 0.3.0 active', *details, f'  {extra}']
        lines = info.stdout.splitlines()
        expected = (retained + active if lines[:1] == retained[:1]
                    else active + retained)
        self.assertEqual(lines, expected)

    def test_remove_exact_release_preserves_other_versions_and_source(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')  # Existing deactivation route.
        other = self.fixture / 'other-source'
        shutil.copytree(PACKAGE, other)
        for name in ('pkg.json', 'metadata/commands.json'):
            path = other / name
            data = json.loads(path.read_bytes())
            data['version'] = '0.3.0'
            path.write_text(json.dumps(data), encoding='utf-8')
        self.run_pkg('install', str(other))
        release = self.store / 'hello-0.2.0'
        kept = self.store / 'hello-0.3.0'
        unrelated = self.store / 'personal.txt'
        unrelated.write_bytes(b'keep this file')

        def files(directory):
            return {p: (p.stat().st_ino, p.read_bytes())
                    for p in directory.rglob('*') if p.is_file()}

        before = (files(kept), files(PACKAGE), files(other))
        self.assertTrue((release / 'pkg.json').is_file())
        result = self.run_pkg('remove', 'hello', '0.2.0')
        self.assertEqual(result.stdout, 'Removed hello 0.2.0\n')
        self.assertFalse(release.exists())
        self.check_selection(b'0.3.0')
        self.assertEqual((files(kept), files(PACKAGE), files(other)), before)
        self.assertEqual(unrelated.read_bytes(), b'keep this file')
        listing = self.run_pkg('list').stdout
        self.assertIn('hello 0.3.0 active', listing)
        self.assertNotIn('hello 0.2.0', listing)
        self.assertNotIn('0.2.0', self.run_pkg('info', 'hello').stdout)

    def test_remove_exact_rejects_modified_missing_and_unowned_files(self):
        outside = self.fixture / 'outside'
        outside.write_bytes(b'not installed')
        for index, mutation in enumerate(('changed', 'missing', 'extra',
                                          'symlink', 'hardlink', 'manifest')):
            with self.subTest(mutation=mutation):
                home = self.fixture / f'home-{index}'
                home.mkdir(mode=0o700)
                self.env['HOME'] = str(home)
                self.run_pkg('install', str(PACKAGE))
                self.run_pkg('remove', 'hello')
                root = home / '.mysh/pkgs'
                release = root / 'hello-0.2.0'
                target = release / 'docs/hello.md'
                if mutation == 'changed':
                    original = target.read_bytes()
                    old = target.stat()
                    target.write_bytes(bytes([original[0] ^ 1]) + original[1:])
                    os.utime(target, ns=(old.st_atime_ns, old.st_mtime_ns))
                elif mutation == 'missing':
                    target.unlink()
                elif mutation == 'extra':
                    (release / 'docs/extra').write_bytes(b'keep me')
                elif mutation == 'symlink':
                    target.unlink()
                    target.symlink_to(outside)
                elif mutation == 'hardlink':
                    target.unlink()
                    os.link(outside, target)
                else:
                    manifest = release / 'pkg.json'
                    manifest.write_bytes(manifest.read_bytes() + b' ')

                def contents():
                    return {p: (p.lstat().st_ino, p.lstat().st_ctime_ns,
                                os.readlink(p) if p.is_symlink() else
                                p.read_bytes()) for p in release.rglob('*')
                            if p.is_symlink() or p.is_file()}

                before = contents()
                result = self.run_pkg('remove', 'hello', '0.2.0', status=1)
                self.assertEqual(result.stdout, '')
                self.assertIn('missing, changed or not owned', result.stderr)
                self.assertEqual(contents(), before)
                self.assertFalse(list(root.glob('.removed-*')))
                self.assertEqual(outside.read_bytes(), b'not installed')

    def test_remove_exact_rejects_invalid_selection(self):
        self.run_pkg('install', str(PACKAGE))
        selected = self.active / 'hello'
        release = self.store / 'hello-0.2.0'
        selected.write_bytes(b'invalid')
        result = self.run_pkg('remove', 'hello', '0.2.0', status=1)
        self.assertIn('selection is unsafe or unavailable', result.stderr)
        self.check_selection(b'invalid')
        self.assertTrue((release / 'pkg.json').is_file())

    def test_remove_exact_accepts_active_selection(self):
        self.run_pkg('install', str(PACKAGE))
        result = self.run_pkg('remove', 'hello', '0.2.0')
        self.assertEqual(result.stdout, 'Removed hello 0.2.0\n')
        self.check_selection(None)
        self.assertFalse((self.store / 'hello-0.2.0').exists())

    def test_remove_exact_rejects_release_without_ownership_stamp(self):
        self.install(PACKAGE, 'hello', '0.2.0')
        release = self.store / 'hello-0.2.0'
        manifest = release / 'pkg.json'
        before = manifest.read_bytes()
        result = self.run_pkg('remove', 'hello', '0.2.0', status=1)
        self.assertIn('missing, changed or not owned', result.stderr)
        self.assertEqual(manifest.read_bytes(), before)
        self.check_selection(None)

    def test_remove_exact_preserves_unloaded_bundle_in_current_catalog(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')
        standard = Path(os.environ['AISHELL_TEST_CATALOG'])
        entries = json.loads(standard.read_bytes())['packages']
        pkg = next(entry for entry in entries if entry['name'] == 'pkg')
        self.assertTrue((self.store / pkg['path']).is_dir())
        release = self.store / 'hello-0.2.0'
        mf = json.loads((release / 'pkg.json').read_bytes())
        entry = {key: mf[key] for key in ('name', 'version', 'description',
                                        'commands')}
        entry['path'] = release.name
        catalog = self.store / 'catalog.json'
        catalog.write_text(json.dumps({'schema_version': 1,
                                       'packages': [entry, pkg]}))
        self.env['AISHELL_CATALOG'] = str(catalog)
        self.run_driver('remove-current-catalog',
                        error_contains='belongs to the current catalog')
        self.assertEqual((release / 'lib/hello.so').read_bytes(),
                         (PACKAGE / 'lib/hello.so').read_bytes())

    def check_refusal_without_detach(self, mode, expected):
        release = self.store / 'hello-0.2.0'

        def inventory():
            return {p: (p.stat().st_ino, p.stat().st_mode, p.stat().st_ctime_ns,
                        p.read_bytes() if p.is_file() else None)
                    for p in (release, *release.rglob('*'))}

        before = inventory()
        result = subprocess.run([BUILD / 'pkg-tests/selection', mode],
                                env=self.env, capture_output=True, text=True,
                                timeout=10)
        self.assertEqual(inventory(), before)
        self.assertFalse(list(self.store.glob('.removed-*')))
        self.check_selection(None)
        self.assertEqual((result.returncode, result.stdout), (0, ''), result)
        self.assertNotIn('unexpected detach attempt', result.stderr)
        self.assertNotIn('identity not checked', result.stderr)
        self.assertIn(expected, result.stderr)

    def test_remove_exact_refuses_changed_directory_metadata(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        (self.store / 'hello-0.2.0/docs').chmod(0o750)
        self.check_refusal_without_detach('remove-dir-metadata',
                                         'missing, changed or not owned')

    def test_remove_exact_refuses_changed_root_xattr(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        release = self.store / 'hello-0.2.0'
        os.setxattr(release, 'user.note', b'keep this metadata')
        self.check_refusal_without_detach('remove-root-metadata',
                                         'missing, changed or not owned')
        self.assertEqual(os.getxattr(release, 'user.note'),
                         b'keep this metadata')

    def test_remove_exact_checks_catalog_entry_identity(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')
        standard = Path(os.environ['AISHELL_TEST_CATALOG'])
        pkg = next(p for p in json.loads(standard.read_bytes())['packages']
                   if p['name'] == 'pkg')
        shutil.copytree(standard.parent / pkg['path'], self.home / pkg['path'])
        entry = {'name': 'sample', 'version': '1.0.0', 'description': 'Sample',
                 'path': 'sample-1.0.0', 'commands': ['sample']}
        (self.home / entry['path']).mkdir(mode=0o700)
        self.env['AISHELL_CATALOG'] = str(test_empty_host.EmptyHost.catalog(
            self, [pkg, entry]))
        self.env['AISHELL_TEST_RELEASE'] = str(self.store / 'hello-0.2.0')
        for mode in ('remove-catalog-identity', 'remove-catalog-stat-fault'):
            with self.subTest(mode=mode):
                self.check_refusal_without_detach(mode, 'current catalog')

    def test_remove_exact_deletes_release_mapped_in_same_shell(self):
        result = subprocess.run(
            [BUILD / 'aishell', '--no-mcp', '--catalog',
             os.environ['AISHELL_TEST_CATALOG'], '--load', 'pkg'],
            input=f'pkg install {PACKAGE}\npkg remove hello\n'
                  'pkg remove hello 0.2.0\nexit\n', env=self.env,
            capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result)
        self.assertIn('Removed hello 0.2.0\n', result.stdout)
        self.assertEqual(result.stderr, '')
        self.check_selection(None)
        self.assertFalse((self.store / 'hello-0.2.0').exists())

    def test_remove_exact_reports_cleanup_failure_after_detach(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        self.run_driver('remove-cleanup', error_contains='release detached; '
                        'cleanup failed in .removed-')
        self.assertFalse((self.store / 'hello-0.2.0').exists())
        residues = list(self.store.glob('.removed-*'))
        self.assertEqual(len(residues), 1)
        self.assertTrue((residues[0] / 'docs/hello.md').is_file())
        self.assertNotIn('hello', self.run_pkg('list').stdout)
        self.check_selection(None)

    def test_remove_exact_stops_before_unlink_on_changed_cleanup_identity(self):
        self.run_pkg('install', str(PACKAGE))
        self.run_pkg('remove', 'hello')
        self.env['AISHELL_CATALOG'] = os.environ['AISHELL_TEST_CATALOG']
        release = self.store / 'hello-0.2.0'

        def inventory(root):
            return {p.relative_to(root): (p.stat().st_ino, p.stat().st_mode,
                    p.read_bytes() if p.is_file() else None)
                    for p in (root, *root.rglob('*'))}

        before = inventory(release)
        result = self.run_driver('remove-cleanup-identity', error_contains=
                                 'release detached; cleanup failed in .removed-')
        self.assertNotIn('unexpected cleanup write attempt', result.stderr)
        self.assertFalse(release.exists())
        residues = list(self.store.glob('.removed-*'))
        self.assertEqual(len(residues), 1)
        self.assertEqual(inventory(residues[0]), before)
        self.check_selection(None)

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

    def test_cli_remove_with_shared_path_hides_catalog_route_reversibly(self):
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
