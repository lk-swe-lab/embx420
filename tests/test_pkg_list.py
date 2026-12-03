"""Compare typed inventory with the real explicit host on the same store."""
from contextlib import chdir
import fcntl
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()


class PkgList(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix='pkg-list-')
        self.addCleanup(scratch.cleanup)
        self.base = Path(scratch.name)
        self.home = self.base / 'home'
        self.home.mkdir(mode=0o700)
        self.store = self.home / '.mysh/pkgs'
        self.env = {'HOME': str(self.home), 'PATH': '/nonexistent', 'LC_ALL': 'C'}
        self.host = [ROOT / 'build/aishell', '--catalog', CATALOG]
        self.driver = ROOT / 'build/pkg-tests/list'

    def call(self, command, status=0, errors=b''):
        result = subprocess.run(command, env=self.env, cwd=self.base,
                                capture_output=True, timeout=10)
        self.assertEqual((result.returncode, result.stderr), (status, errors),
                         result)
        return result.stdout

    def cli(self, *args, **kwargs):
        return self.call([*self.host, '--load', 'pkg', 'pkg', *args], **kwargs)

    def install_two(self):
        item = next(p for p in json.loads(CATALOG.read_bytes())['packages']
                    if p['name'] == 'hello')
        source = CATALOG.parent / item['path']
        self.cli('install', source)
        copy = self.base / 'second'
        shutil.copytree(source, copy)
        for leaf in ('pkg.json', 'metadata/commands.json'):
            path = copy / leaf
            data = json.loads(path.read_bytes())
            data['version'] = '8.1.2'
            path.write_text(json.dumps(data))
        self.cli('install', copy)
        return item['version']

    def bounded(self, *args, **kwargs):
        return self.call([self.driver, '--bounded', *args], **kwargs)

    def locked_store(self):
        self.store.parent.mkdir(mode=0o700)
        self.store.mkdir(mode=0o700)
        lock = self.store / '.lock'
        lock.write_bytes(b'unchanged')
        lock.chmod(0o640)
        return lock

    def snapshot(self):
        result = {}
        for path in (self.home, *sorted(self.home.rglob('*'))):
            s = path.lstat()
            data = path.read_bytes() if path.is_file() else None
            result[path] = (s.st_ino, s.st_mode, s.st_nlink, s.st_size,
                            s.st_mtime_ns, s.st_ctime_ns, data)
        return result

    def test_bounded_list_does_not_create_lock(self):
        before = self.snapshot()
        self.assertEqual(self.bounded(), b'')
        self.assertEqual(self.snapshot(), before)
        self.store.parent.mkdir(mode=0o700)
        self.store.mkdir(mode=0o700)
        before = self.snapshot()
        self.assertEqual(self.bounded('{}', status=1), b'')
        self.assertEqual(self.snapshot(), before)
        self.assertEqual(self.cli('list'), b'')  # CLI still creates the lock
        (self.store / '.lock').unlink()
        (self.store / '.lock').mkdir()
        before = self.snapshot()
        self.assertEqual(self.bounded('{}', status=1), b'')
        self.assertEqual(self.snapshot(), before)

    def test_bounded_list_busy_does_not_scan(self):
        lock = self.locked_store()
        before = self.snapshot()
        with lock.open('r+b') as file:
            fcntl.lockf(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.env['PKG_LIST_NO_SCAN'] = '1'
            self.assertEqual(self.bounded('{}', status=1), b'')
        del self.env['PKG_LIST_NO_SCAN']
        self.assertEqual(self.bounded('{}'), b'')
        self.assertEqual(self.snapshot(), before)

    def test_bounded_list_rejects_input_before_store_access(self):
        self.install_two()
        self.env['PKG_LIST_NO_STORE'] = '1'
        for obj in ('{"name":"hello"}', '{"":null}', 'null', '[]', '0'):
            with self.subTest(obj=obj):
                self.assertEqual(self.bounded(obj, status=2), b'')

    def test_bounded_list_counts_root_entries_before_filtering(self):
        self.locked_store()
        for i in range(253):  # . and .., plus .lock and invalid/hidden files
            (self.store / f'.junk-{i}').touch()
        self.env['PKG_LIST_EXPECT_ROOT_ENTRIES'] = '256'
        self.assertEqual(self.bounded(), b'')
        (self.store / 'not-a-release').touch()
        self.env['PKG_LIST_EXPECT_ROOT_ENTRIES'] = '257'
        self.assertEqual(self.bounded(status=3), b'')
        self.assertEqual(self.cli('list'), b'')

    def populate(self, count, nested_entries=None):
        version = self.install_two()
        source = self.store / f'hello-{version}'
        shutil.rmtree(self.store / 'hello-8.1.2')
        shutil.rmtree(self.store / '.active')
        # Validation checks file type and mode, but does not load the library.
        (source / 'lib/hello.so').write_bytes(b'')
        for i in range(count):
            target = self.store / f'hello-8.2.{i}'
            shutil.copytree(source, target)
            self.set_release(target, f'8.2.{i}', nested_entries)
        shutil.rmtree(source)

    def set_release(self, target, version, nested_entries):
        path = target / 'pkg.json'
        manifest = json.loads(path.read_bytes())
        manifest['version'] = version
        metadata = target / 'metadata/commands.json'
        doc = json.loads(metadata.read_bytes())
        doc['version'] = version
        metadata.write_text(json.dumps(doc))
        if nested_entries is not None:
            # Count every entry in every directory, including dot entries.
            paths = list(target.rglob('*'))
            entries = len(paths) + 2 * (1 + sum(p.is_dir() for p in paths))
            for i in range(entries, nested_entries):
                leaf = f'extra-{i:02}'
                (target / leaf).touch()
                manifest['files'].append(leaf)
            manifest['files'].sort()
        path.write_text(json.dumps(manifest))

    def test_bounded_list_limits_discard_result(self):
        self.populate(64)
        text = self.cli('list')
        self.assertEqual(len(text.splitlines()), 64)
        self.assertEqual(self.bounded('{}'), text)
        target = self.store / 'hello-8.2.64'
        shutil.copytree(self.store / 'hello-8.2.0', target)
        self.set_release(target, '8.2.64', None)
        before = self.snapshot()
        self.env['PKG_LIST_EXPECT_COPIES'] = '64'
        self.assertEqual(self.bounded('{}', status=3), b'')
        self.assertEqual(self.snapshot(), before)
        self.assertEqual(len(self.cli('list').splitlines()), 65)

    def test_bounded_list_counts_nested_entries_across_releases(self):
        self.populate(64, nested_entries=64)
        text = self.cli('list')
        self.assertEqual(len(text.splitlines()), 64)
        self.env['PKG_LIST_EXPECT_NESTED_ENTRIES'] = '4096'
        self.assertEqual(self.bounded('{}'), text)
        target = self.store / 'hello-8.2.0'
        self.set_release(target, '8.2.0', 65)
        self.env['PKG_LIST_EXPECT_NESTED_ENTRIES'] = '4097'
        self.assertEqual(self.bounded('{}', status=3), b'')
        self.assertEqual(self.cli('list'), text)

    def test_bounded_list_charges_all_reads_and_eof_probes(self):
        version = self.install_two()
        target = self.store / f'hello-{version}'
        shutil.rmtree(self.store / 'hello-8.1.2')
        self.store.joinpath('.active/hello').write_text(version)
        library = target / 'lib/hello.so'
        paths = [p for p in self.store.rglob('*') if p.is_file() and
                 p not in (library, self.store / '.lock')]
        size = 8 * 1024 * 1024 - 1 - sum(p.stat().st_size + 1 for p in paths)
        with library.open('r+b') as file:
            file.truncate(size)
        text = f'hello {version} active\n'.encode()
        self.assertEqual(self.bounded(), text)
        with library.open('r+b') as file:
            file.truncate(size + 1)
        self.assertEqual(self.bounded(status=3), b'')
        self.assertEqual(self.cli('list'), text)

    def test_bounded_list_does_not_refund_invalid_file_bytes(self):
        self.locked_store()
        for i in range(128):
            package = self.store / f'invalid-{i}'
            package.mkdir(mode=0o700)
            with (package / 'pkg.json').open('wb') as file:
                file.truncate(65535)  # invalid JSON, exactly 64 KiB charged
        self.assertEqual(self.bounded(), b'')
        package = self.store / 'invalid-last'
        package.mkdir(mode=0o700)
        (package / 'pkg.json').touch()  # only the EOF probe exceeds budget
        self.assertEqual(self.bounded(status=3), b'')

    def test_bounded_list_caps_interrupted_reads(self):
        self.install_two()
        text = self.cli('list')
        for probe in ('0', '1'):
            with self.subTest(probe=probe):
                if probe == '1':
                    self.env['PKG_LIST_INTERRUPT_PROBE'] = '1'
                self.env['PKG_LIST_INTERRUPTS'] = '8'
                self.assertEqual(self.bounded(), text)
                self.env['PKG_LIST_INTERRUPTS'] = '9'
                self.assertEqual(self.bounded(status=3), b'')

    def test_empty_store(self):
        self.assertEqual(self.cli('list'), b'')
        self.assertEqual(self.call([self.driver]), b'')
        self.assertEqual(self.call([self.driver, '{}']), b'')
        self.assertFalse(self.store.exists())

    def test_typed_rows_match_cli_order_and_persisted_selection(self):
        version = self.install_two()
        text = self.cli('list')
        self.assertCountEqual(text.decode().splitlines(),
                              [f'hello {version} retained', 'hello 8.1.2 active'])
        self.assertEqual(self.call([self.driver, '{}']), text)
        self.assertEqual(self.call([self.driver]), text)
        self.assertEqual(json.loads(self.call([*self.host, '--loaded-json'])),
                         {'schema_version': 1, 'packages': []})


    def test_adapter_uses_registered_provider(self):
        self.env['PKG_LIST_PROBE_PROVIDER'] = '1'
        self.assertEqual(self.call([self.driver, '{}']),
                         b'provider-probe 1.2.3 retained\n')

    def test_native_dso_checks_optional_tail_before_using_it(self):
        self.install_two()
        text = self.cli('list')
        pkg = next(p for p in json.loads(CATALOG.read_bytes())['packages']
                   if p['name'] == 'pkg')
        module = CATALOG.parent / pkg['path'] / 'lib/pkg.so'
        for size in (80, 88, 95):
            with self.subTest(size=size):
                self.assertEqual(self.call([self.driver, '--module', module,
                                            str(size)]), text)
        self.assertEqual(self.call([self.driver, '--module', module, '96']),
                         b'provider-probe 1.2.3 retained\n')
        self.env['PKG_LIST_NULL_TAIL'] = '1'
        self.assertEqual(self.call([self.driver, '--module', module, '96']),
                         text)

    def test_extra_cli_and_decoded_fields_rejected_before_store(self):
        self.install_two()
        with (self.store / '.lock').open('r+b') as lock:
            fcntl.lockf(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual(self.cli('list', status=1,
                                      errors=b'pkg: store unavailable\n'), b'')
            self.assertEqual(self.call([self.driver, '{}'], status=1), b'')
            for arg in ('--', '--help', 'hello', ''):
                with self.subTest(arg=arg):
                    self.assertEqual(self.cli('list', arg, status=2, errors=(
                        b'pkg: invalid arguments; use pkg --help\n')), b'')
            for obj in ('{"name":"hello"}', '{"":null}', 'null', '[]', 'false',
                        '0', '""'):
                with self.subTest(obj=obj):
                    self.assertEqual(self.call([self.driver, obj], status=2),
                                     b'')

    def test_failure_after_a_row_drops_the_structured_result(self):
        self.install_two()
        self.env['PKG_LIST_SCAN_FAULT'] = '1'
        self.assertEqual(self.call([self.driver, '{}'], status=1), b'')
        self.assertEqual(self.bounded('{}', status=1), b'')
        del self.env['PKG_LIST_SCAN_FAULT']
        self.assertEqual(self.call([self.driver, '{}']), self.cli('list'))
        before = self.snapshot()
        self.assertEqual(self.bounded('{}'), self.cli('list'))
        self.assertEqual(self.snapshot(), before)

    def test_operational_faults_fail_the_structured_call(self):
        self.install_two()
        for fault in ('active-dir', 'release-dir', 'manifest-read',
                      'metadata-read', 'selection-read', 'record-alloc',
                      'parse-alloc', 'nested-scan'):
            with self.subTest(fault=fault):
                self.env['PKG_LIST_FAULT'] = fault
                self.assertEqual(self.call([self.driver, '{}'], status=1), b'')

    def test_operational_errors_with_data_like_errno_fail_the_structured_call(self):
        self.install_two()
        for fault in ('selection-read-einval', 'manifest-read-einval',
                      'active-fstat', 'release-fstat', 'root-fstat',
                      'payload-parent-open', 'inventory-fstatat',
                      'selection-close'):
            with self.subTest(fault=fault):
                self.env['PKG_LIST_FAULT'] = fault
                self.assertEqual(self.call([self.driver, '{}'], status=1), b'')

    def test_wrong_type_selection_socket_is_retained(self):
        version = self.install_two()
        selection = self.store / '.active/hello'
        selection.unlink()
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as fixture:
            with chdir(selection.parent):
                fixture.bind(selection.name)
            expected = [f'hello {version} retained', 'hello 8.1.2 retained']
            text = self.cli('list')
            self.assertCountEqual(text.decode().splitlines(), expected)
            self.assertEqual(self.call([self.driver, '{}']), text)

    def test_wrong_type_manifest_socket_is_skipped(self):
        version = self.install_two()
        manifest = self.store / f'hello-{version}' / 'pkg.json'
        manifest.unlink()
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as fixture:
            with chdir(manifest.parent):
                fixture.bind(manifest.name)
            expected = b'hello 8.1.2 active\n'
            self.assertEqual(self.cli('list'), expected)
            self.assertEqual(self.call([self.driver, '{}']), expected)

    def test_invalid_and_missing_store_data_keep_cli_semantics(self):
        version = self.install_two()
        release = self.store / f'hello-{version}'
        (release / 'pkg.json').write_bytes(b'{')
        (self.store / 'unrelated').touch()
        selection = self.store / '.active/hello'
        for value in (b'invalid', None):
            with self.subTest(selection=value):
                if value is None:
                    selection.unlink()
                else:
                    selection.write_bytes(value)
                expected = b'hello 8.1.2 retained\n'
                self.assertEqual(self.cli('list'), expected)
                self.assertEqual(self.call([self.driver, '{}']), expected)
        selection.parent.rmdir()
        self.assertEqual(self.call([self.driver, '{}']), expected)

    def test_native_pkg_help_covers_the_accepted_forms(self):
        before = self.snapshot()
        usage = self.cli('--help')
        self.assertEqual(usage.splitlines()[:7], [
            b'Usage: pkg list',
            b'       pkg info NAME',
            b'       pkg install [--] DIRECTORY',
            b'       pkg use NAME VERSION',
            b'       pkg remove NAME VERSION',
            b'       pkg remove [--] NAME  (deactivate only)',
            b'       pkg -h | --help',
        ])
        self.assertEqual(self.cli('-h'), usage)
        self.assertEqual(self.call([*self.host, '--load', 'help', '--load',
                                    'pkg', 'help', 'pkg']), usage)
        item = next(p for p in json.loads(CATALOG.read_bytes())['packages']
                    if p['name'] == 'pkg')
        bundle = CATALOG.parent / item['path']
        metadata = json.loads((bundle / 'metadata/commands.json').read_bytes())
        self.assertEqual(metadata['commands'][0]['usage'].encode() + b'\n',
                         usage)
        self.assertIn(usage, (bundle / 'docs/pkg.md').read_bytes())
        self.assertEqual(self.snapshot(), before)

    def test_native_pkg_syntax_errors_leave_store_unchanged(self):
        self.install_two()
        before = self.snapshot()
        for args in ((), ('help',), ('--he',), ('-hh',), ('-h-',),
                     ('--help', 'list'), ('--', 'list'), ('list', '--'),
                     ('info',), ('info', '--', 'hello'), ('info', '-h'),
                     ('install', ''), ('install', '--'), ('install', '-name'),
                     ('install', '--', ''), ('install', 'directory', '--'),
                     ('use', 'hello'), ('use', '--', 'hello', '8.1.2'),
                     ('use', 'hello', '8.1'), ('remove', '--', '-name'),
                     ('remove', 'hello', '8.1'),
                     ('remove', '--', 'hello', '8.1.2'),
                     ('remove', 'hello', '8.1.2', '--help')):
            with self.subTest(args=args):
                self.assertEqual(self.cli(*args, status=2, errors=(
                    b'pkg: invalid arguments; use pkg --help\n')), b'')
        self.assertEqual(self.snapshot(), before)

    def test_native_pkg_boundary_and_remove_forms_with_posix_getopt(self):
        self.env['POSIXLY_CORRECT'] = '1'
        item = next(p for p in json.loads(CATALOG.read_bytes())['packages']
                    if p['name'] == 'hello')
        version = item['version']
        source = self.base / '--help with space'
        shutil.copytree(CATALOG.parent / item['path'], source)
        self.assertEqual(self.cli('install', '--', source.name),
                         f'Installed hello {version}\n'.encode())
        self.assertEqual(self.cli('list'), f'hello {version} active\n'.encode())
        self.assertIn(b'Owned paths', self.cli('info', 'hello'))
        for args in [('hello',), ('--', 'hello')]:
            self.assertIn(b'deactivated', self.cli('remove', *args))
            self.assertEqual(self.cli('list'),
                             f'hello {version} retained\n'.encode())
            self.assertEqual(self.cli('use', 'hello', version),
                             f'Selected hello {version}\n'.encode())
        self.cli('remove', 'hello')
        self.assertEqual(self.cli('remove', 'hello', version),
                         f'Removed hello {version}\n'.encode())
        self.assertEqual(self.cli('list'), b'')

    def test_help_and_schema_are_views_of_the_same_operation(self):
        md, doc, schema = [self.call([self.driver, '--doc', str(i)])
                           for i in range(3)]
        doc = json.loads(doc)
        self.assertEqual(doc['name'], 'pkg_list')
        self.assertEqual(doc['usage'], 'pkg list')
        self.assertEqual(self.cli('--help').splitlines()[0],
                         ('Usage: ' + doc['usage']).encode())
        self.assertEqual(md.decode(),
                         f"# `{doc['usage']}`\n\n{doc['description']}\n")
        self.assertEqual(json.loads(schema), doc['inputSchema'])
        self.assertEqual(doc['inputSchema'], {'type': 'object', 'properties': {},
                                             'additionalProperties': False})
        output = doc['outputSchema']
        self.assertEqual(output['type'], 'object')
        self.assertEqual(output['required'], ['rows'])
        self.assertFalse(output['additionalProperties'])
        self.assertEqual(output['properties']['rows']['type'], 'array')
        row = output['properties']['rows']['items']
        self.assertEqual(row, {'type': 'object', 'additionalProperties': False,
                               'required': ['name', 'version', 'selection'],
                               'properties': {'name': {'type': 'string'},
                                              'version': {'type': 'string'},
                                              'selection': {'enum': ['retained',
                                                                     'active']}}})


if __name__ == '__main__':
    unittest.main()
