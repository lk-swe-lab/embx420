"""Test the real AiShell loop with a disposable laptop endpoint."""
import errno
import hashlib
import importlib.metadata
import json
import os
import pty
import resource
from pathlib import Path
import select
import shutil
import socket
import stat
import struct
import subprocess
import tempfile
import termios
import time
import tty
import unittest
import sys

import test_empty_host

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.getenv('AISHELL_TEST_PROGRAM',
                         ROOT / 'build/aishell')).resolve()
RELAY = [sys.executable, '-I', '-B', str(ROOT / 'scripts/mcp_relay.py')]
INIT = {'protocolVersion': '2025-11-25', 'capabilities': {},
        'clientInfo': {'name': 'transport-test', 'version': '1'}}


def request(method, ident=None, **params):
    value = {'jsonrpc': '2.0', 'method': method, 'params': params}
    if ident is not None:
        value['id'] = ident
    return json.dumps(value, ensure_ascii=False).encode() + b'\n'


class Transport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='mcp-')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.run_dir = self.root / 'r'
        self.run_dir.mkdir(mode=0o700)
        self.endpoint = self.run_dir / 'mcp.sock'
        self.key = os.urandom(32)
        self.token = self.run_dir / 'server.token'
        self.token.write_bytes(self.key)
        self.token.chmod(0o600)
        self.env = {'HOME': str(self.run_dir), 'PATH': '/nonexistent',
                    'LC_ALL': 'C'}
        if 'ASAN_OPTIONS' in os.environ:
            self.env['ASAN_OPTIONS'] = os.environ['ASAN_OPTIONS']
        self.host = [PROGRAM, '--no-mcp']

    def fault_host(self):
        path = Path(os.environ['AISHELL_FAULT_PROGRAM']).resolve()
        return [path, '--no-mcp']

    def start_host(self, stdin=subprocess.PIPE, stderr=subprocess.PIPE,
                   pass_fds=()):
        self.child = subprocess.Popen(self.host, stdin=stdin, bufsize=0,
                                      stdout=subprocess.PIPE,
                                      stderr=stderr, pass_fds=pass_fds,
                                      cwd=self.run_dir, env=self.env)
        self.addCleanup(self.reap, self.child)

    def reap(self, child=None):
        child = self.child if child is None else child
        if child.poll() is None:
            child.kill()
        child.communicate(timeout=5)
        for stream in (child.stdin, child.stdout, child.stderr):
            if stream is not None:
                stream.close()

    def output(self, expected):
        stream = self.child.stdout
        assert stream is not None
        self.assertTrue(select.select([stream], [], [], 5)[0],
                        f'no shell output: expected {expected!r}')
        self.assertEqual(stream.readline(), expected)

    def diagnostic(self, expected):
        stream = self.child.stderr
        assert stream is not None
        self.assertTrue(select.select([stream], [], [], 5)[0],
                        f'no diagnostic: expected {expected!r}')
        self.assertEqual(stream.readline(), expected)

    def local(self, data):
        assert self.child.stdin is not None
        self.child.stdin.write(data)

    def start_service(self):
        self.local(b':mcp start .\n:mcp status\n')
        self.output(b'mcp: on\n')

    def ls_catalog(self):
        catalog = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
        self.host.extend(['--catalog', str(catalog)])

    def rpc(self, peer, reader, method, **params):
        peer.sendall(request(method, 2, **params))
        reply = json.loads(reader.readline())
        self.assertEqual(reply['id'], 2)
        return reply

    def connect(self):
        peer = socket.socket(socket.AF_UNIX)
        self.addCleanup(peer.close)
        peer.settimeout(5)
        peer.connect(str(self.endpoint))
        return peer

    def admit(self):
        peer = self.connect()
        peer.sendall(self.key)
        self.assertEqual(peer.recv(1), b'\x01')
        return peer

    def ready(self, peer, reader):
        peer.sendall(request('initialize', 1, **INIT))
        self.assertEqual(json.loads(reader.readline())['result']
                         ['protocolVersion'], '2025-11-25')
        peer.sendall(request('notifications/initialized'))

    def assert_closed(self, reader):
        try:
            self.assertEqual(reader(1), b'')
        except ConnectionResetError:
            pass  # Linux may reset if there were unread bytes.

    def upload_bundle(self):
        catalog = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
        entry = next(p for p in json.loads(catalog.read_bytes())['packages']
                     if p['name'] == 'hello')
        directory = catalog.parent / entry['path']
        files = [(p.relative_to(directory).as_posix(), p.read_bytes())
                 for p in sorted(directory.rglob('*')) if p.is_file()]
        return entry['version'], dict(sorted(files))

    def approve_upload(self, files):
        digest = hashlib.sha256()
        for path, data in files.items():
            digest.update(f'{path}\n{len(data)}\n'.encode() + data)
        approval = self.run_dir / 'upload.sha256'
        approval.write_text(digest.hexdigest() + '\n')
        approval.chmod(0o600)

    def start_upload_admin(self):
        self.start_host()
        self.local(b':mcp start-admin .\n:mcp status\n')
        self.output(b'mcp: on (package admin)\n')

    def upload_rpc(self, peer, reader, tool, **arguments):
        reply = self.rpc(peer, reader, 'tools/call', name=tool,
                         arguments=arguments)
        self.assertIn('result', reply)
        return reply['result']['structuredContent']

    def upload_inventory(self, files):
        return [{'path': path, 'size': len(data)}
                for path, data in files.items()]

    def upload_chunks(self, files, ident):
        for index, data in enumerate(files.values()):
            for offset in range(0, len(data), 1024):
                yield dict(upload_id=ident, file_id=index, offset=offset,
                           data=data[offset:offset + 1024].hex())

    def test_upload_install_does_not_activate(self):
        version, files = self.upload_bundle()
        self.approve_upload(files)
        self.start_upload_admin()
        store = self.run_dir / '.mysh/pkgs'
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            def call(tool, **args):
                return self.upload_rpc(peer, reader, tool, **args)

            listing = self.rpc(peer, reader, 'tools/list')['result']['tools']
            self.assertIn('pkg_upload_begin', {t['name'] for t in listing})
            begin = call('pkg_upload_begin', files=self.upload_inventory(files))
            self.assertEqual(begin['status'], 'ok')
            ident = begin['upload_id']
            for chunk in self.upload_chunks(files, ident):
                self.assertEqual(call('pkg_upload_chunk', **chunk)['status'],
                                 'ok')
            self.assertEqual(call('pkg_upload_finish', upload_id=ident)
                             ['status'], 'ok')
            self.assertFalse(store.exists())
            result = call('pkg_install', upload_id=ident)
            self.assertEqual(result, {'status': 'ok', 'committed': True,
                                      'name': 'hello', 'version': version})
            for path, data in files.items():
                self.assertEqual((store / f'hello-{version}' / path)
                                 .read_bytes(), data)
            self.assertFalse((store / '.active').exists())
            listing = self.rpc(peer, reader, 'tools/list')['result']['tools']
            self.assertNotIn('hello', {t['name'] for t in listing})

    def test_upload_preserves_only_declared_command_executables(self):
        home = self.root / 'home'
        store = home / '.mysh/pkgs'
        for directory in (home, store.parent, store):
            directory.mkdir(mode=0o700)
        self.env['HOME'] = str(home)
        version, files = self.upload_bundle()
        manifest = json.loads(files['pkg.json'])
        files.update({'bin/hello': b'wrapper fixture\n',
                      'bin/support': b'ordinary payload\n'})
        manifest['files'] = sorted(set(files) - {'pkg.json'})
        files['pkg.json'] = json.dumps(manifest).encode()
        files = dict(sorted(files.items()))
        self.approve_upload(files)
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            def call(tool, **args):
                return self.upload_rpc(peer, reader, tool, **args)

            begin = call('pkg_upload_begin', files=self.upload_inventory(files))
            self.assertEqual(begin['status'], 'ok')
            ident = begin['upload_id']
            for chunk in self.upload_chunks(files, ident):
                self.assertEqual(call('pkg_upload_chunk', **chunk)['status'],
                                 'ok')
            self.assertEqual(call('pkg_upload_finish', upload_id=ident)
                             ['status'], 'ok')
            self.assertEqual(list(store.iterdir()), [])
            staged = self.run_dir / '.mcp-upload/bin'
            self.assertEqual(stat.S_IMODE((staged / 'hello').stat().st_mode),
                             0o700)
            self.assertEqual(stat.S_IMODE((staged / 'support').stat().st_mode),
                             0o600)
            self.assertEqual(call('pkg_install', upload_id=ident),
                             {'status': 'ok', 'committed': True,
                              'name': 'hello', 'version': version})
        release = store / f'hello-{version}'
        for name, mode in [('bin/hello', 0o700), ('bin/support', 0o600)]:
            self.assertEqual((release / name).read_bytes(), files[name])
            self.assertEqual(stat.S_IMODE((release / name).stat().st_mode),
                             mode)
        self.assertFalse((release.parent / '.active').exists())

    def test_upload_policy_excludes_run_directory_inside_store(self):
        home = self.run_dir
        store = home / '.mysh/pkgs'
        store.parent.mkdir(mode=0o700)
        store.mkdir(mode=0o700)
        self.run_dir = store / 'run'
        self.run_dir.mkdir(mode=0o700)
        self.endpoint = self.run_dir / 'mcp.sock'
        shutil.copy2(self.token, self.run_dir / self.token.name)
        self.approve_upload({'pkg.json': b'{}'})
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            tools = self.rpc(peer, reader, 'tools/list')['result']['tools']
            names = {tool['name'] for tool in tools}
            self.assertIn('pkg_activate', names)
            self.assertNotIn('pkg_upload_begin', names)
            self.assertNotIn('pkg_install', names)
        self.assertEqual(set(store.iterdir()), {self.run_dir})

    def test_upload_requires_private_local_approval_and_admin(self):
        _, files = self.upload_bundle()
        self.approve_upload(files)
        self.start_host()
        self.start_service()
        for listener in ('read-only', 'unsafe-approval'):
            if listener == 'unsafe-approval':
                (self.run_dir / 'upload.sha256').chmod(0o644)
                self.local(b':mcp stop\n:mcp start-admin .\n:mcp status\n')
                self.output(b'mcp: on (package admin)\n')
            with self.admit() as peer, peer.makefile('rb') as reader:
                self.ready(peer, reader)
                listing = self.rpc(peer, reader, 'tools/list')['result']
                self.assertNotIn('pkg_install', {t['name'] for t in
                                                 listing['tools']})
                reply = self.rpc(peer, reader, 'tools/call',
                                 name='pkg_upload_begin',
                                 arguments={'files': self.upload_inventory(files)})
                self.assertEqual(reply['error']['code'], -32602)
        self.assertFalse((self.run_dir / '.mcp-upload').exists())

    def test_upload_rejects_invalid_inventory_and_preserves_offset(self):
        files = {'pkg.json': b'xyz'}
        self.approve_upload(files)
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            def call(tool, **args):
                return self.upload_rpc(peer, reader, tool, **args)

            good = self.upload_inventory(files)
            for inventory in ([], good + good,
                              [{'path': '../bad', 'size': 1}] + good,
                              [{'path': '/tmp/bad', 'size': 1}] + good,
                              [{'path': 'a/b/c/d/e', 'size': 1}] + good,
                              [{'path': 'a', 'size': 1},
                               {'path': 'a/b', 'size': 1}] + good,
                              [{'path': 'a', 'size': 2097152}] + good,
                              self.upload_inventory({f'f{i:02}': b'x'
                                                     for i in range(16)}) + good):
                self.assertEqual(call('pkg_upload_begin', files=inventory)
                                 ['status'], 'invalid_request')
                self.assertFalse((self.run_dir / '.mcp-upload').exists())
            ident = call('pkg_upload_begin', files=good)['upload_id']
            self.assertEqual(call('pkg_upload_begin', files=good)['status'],
                             'busy')
            for tool in ('pkg_install', 'pkg_upload_finish'):
                self.assertEqual(call(tool, upload_id=ident)['status'],
                                 'incomplete')
            args = dict(upload_id=ident, file_id=0, offset=0, data='78')
            for bad in (dict(args, offset=1), dict(args, file_id=1)):
                self.assertEqual(call('pkg_upload_chunk', **bad)['status'],
                                 'wrong_offset')
            for bad in (dict(args, data='x0'), dict(args, data='78' * 1025),
                        dict(args, data='78' * 4), dict(args, path='local')):
                self.assertEqual(call('pkg_upload_chunk', **bad)['status'],
                                 'invalid_request')
            self.assertEqual(call('pkg_upload_chunk', **args)['status'], 'ok')
            self.assertEqual(call('pkg_upload_chunk', **args)['status'],
                             'wrong_offset')
            stage = self.run_dir / '.mcp-upload'
            self.assertEqual((stage / 'pkg.json').read_bytes(), b'x')
            self.assertEqual(call('pkg_upload_abort', upload_id=ident)
                             ['status'], 'ok')
            self.assertFalse(stage.exists())

    def test_upload_rejects_digest_mismatch_and_invalid_bundle(self):
        files = {'pkg.json': b'not JSON'}
        self.approve_upload(files)
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            for payload, status in ((b'wrong JS', 'digest_mismatch'),
                                    (b'not JSON', 'invalid_bundle')):
                ident = self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                        files=self.upload_inventory(files))['upload_id']
                self.assertEqual(self.upload_rpc(
                    peer, reader, 'pkg_upload_chunk', upload_id=ident,
                    file_id=0, offset=0, data=payload.hex())['status'], 'ok')
                self.assertEqual(self.upload_rpc(peer, reader, 'pkg_upload_finish',
                                                 upload_id=ident)['status'], status)
                self.assertFalse((self.run_dir / '.mcp-upload').exists())
                self.assertFalse((self.run_dir / '.mysh').exists())
                self.assertEqual(self.upload_rpc(peer, reader, 'pkg_install',
                                                 upload_id=ident)['status'],
                                 'unknown_upload')

    def test_upload_disconnect_discards_partial_files_and_id(self):
        _, files = self.upload_bundle()
        self.approve_upload(files)
        self.start_upload_admin()
        stage = self.run_dir / '.mcp-upload'
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            ident = self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                    files=self.upload_inventory(files))['upload_id']
            first = next(self.upload_chunks(files, ident))
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_upload_chunk',
                                             **first)['status'], 'ok')
            self.assertTrue(stage.is_dir())
        for _ in range(100):
            if not stage.exists():
                break
            time.sleep(0.01)
        self.assertFalse(stage.exists())
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_upload_finish',
                                             upload_id=ident)['status'],
                             'unknown_upload')
            self.assertNotEqual(self.upload_rpc(
                peer, reader, 'pkg_upload_begin',
                files=self.upload_inventory(files))['upload_id'], ident)

    def check_upload_begin_recovery(self, fault):
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = fault
        files = {'pkg.json': b'{}'}
        self.approve_upload(files)
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            def begin():
                return self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                       files=self.upload_inventory(files))

            self.assertEqual(begin(), {'status': 'io_error', 'committed': False})
            self.assertFalse((self.run_dir / '.mcp-upload').exists())
            resumed = begin()
            self.assertEqual(resumed['status'], 'ok')
            self.assertEqual(self.upload_rpc(
                peer, reader, 'pkg_upload_abort', upload_id=resumed['upload_id']
            )['status'], 'ok')
            self.assertFalse((self.run_dir / '.mcp-upload').exists())
            self.assertFalse((self.run_dir / '.mysh').exists())

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the fault host')
    def test_upload_rolls_back_after_stage_stat_error(self):
        self.check_upload_begin_recovery('mcp-upload-stage-stat')

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the fault host')
    def test_upload_rolls_back_after_pin_open_error(self):
        self.check_upload_begin_recovery('mcp-upload-pin-open')

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the fault host')
    def test_upload_rolls_back_after_pin_stat_error(self):
        self.check_upload_begin_recovery('mcp-upload-pin-stat')

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the fault host')
    def test_upload_leaves_stage_when_identity_is_unknown(self):
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = 'mcp-upload-no-identity'
        files = {'pkg.json': b'{}'}
        self.approve_upload(files)
        self.start_upload_admin()
        stage = self.run_dir / '.mcp-upload'
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            for _ in range(2):
                reply = self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                        files=self.upload_inventory(files))
                self.assertEqual(reply, {'status': 'io_error',
                                         'committed': False})
                self.assertEqual(list(stage.iterdir()), [])
        self.assertFalse((self.run_dir / '.mysh').exists())

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the fault host')
    def test_upload_cleans_partial_stage_on_enospc(self):
        files = {'pkg.json': b'not JSON'}
        self.approve_upload(files)
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = 'mcp-upload-enospc'
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            begin = self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                    files=self.upload_inventory(files))
            ident = begin['upload_id']
            reply = self.upload_rpc(peer, reader, 'pkg_upload_chunk',
                                    **next(self.upload_chunks(files, ident)))
            self.assertEqual(reply, {'status': 'io_error', 'committed': False})
            self.assertFalse((self.run_dir / '.mcp-upload').exists())
            self.assertFalse((self.run_dir / '.mysh').exists())

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the fault host')
    def test_upload_install_reports_postcommit_close_error(self):
        version, files = self.upload_bundle()
        self.approve_upload(files)
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = 'mcp-install-postcommit'
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            def call(tool, **args):
                return self.upload_rpc(peer, reader, tool, **args)

            ident = call('pkg_upload_begin', files=self.upload_inventory(files))[
                'upload_id']
            for args in self.upload_chunks(files, ident):
                self.assertEqual(call('pkg_upload_chunk', **args)['status'], 'ok')
            self.assertEqual(call('pkg_upload_finish', upload_id=ident)['status'],
                             'ok')
            self.assertEqual(call('pkg_install', upload_id=ident), {
                'status': 'committed_with_error', 'committed': True,
                'name': 'hello', 'version': version})
            self.assertEqual(call('pkg_install', upload_id=ident)['status'],
                             'unknown_upload')
        self.assertFalse((self.run_dir / '.mcp-upload').exists())
        store = self.run_dir / '.mysh/pkgs'
        self.assertFalse((store / '.active').exists())
        self.assertEqual((store / f'hello-{version}/lib/hello.so').read_bytes(),
                         files['lib/hello.so'])

    @unittest.skipUnless(os.getenv('AISHELL_TEST_UPLOAD_EXPIRY') == '1',
                         'opt-in real upload expiry check (60 seconds)')
    def test_upload_expiry_discards_stage_without_disconnect(self):
        files = {'pkg.json': b'x'}
        self.approve_upload(files)
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            begin = self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                    files=self.upload_inventory(files))
            stage = self.run_dir / '.mcp-upload'
            self.assertTrue(stage.exists())
            until = time.monotonic() + 65
            while stage.exists() and time.monotonic() < until:
                time.sleep(0.1)
            self.assertFalse(stage.exists())
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_install',
                                             upload_id=begin['upload_id'])['status'],
                             'unknown_upload')
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})

    def test_upload_crash_requires_local_cleanup_and_never_replays(self):
        files = {'pkg.json': b'xyz'}
        self.approve_upload(files)
        self.start_upload_admin()
        stage = self.run_dir / '.mcp-upload'
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            begin = self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                    files=self.upload_inventory(files))
            ident = begin['upload_id']
            chunk = dict(upload_id=ident, file_id=0, offset=0, data='78')
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_upload_chunk',
                                             **chunk)['status'], 'ok')
            self.child.kill()
            self.child.wait(timeout=5)
        self.endpoint.unlink()  # Local operator removes the leftover socket.
        self.start_upload_admin()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_install',
                                             upload_id=ident)['status'],
                             'unknown_upload')
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                             files=self.upload_inventory(files))
                             ['status'], 'io_error')
            self.assertEqual((stage / 'pkg.json').read_bytes(), b'x')
            self.assertFalse((self.run_dir / '.mysh').exists())
            shutil.rmtree(stage)  # Local operator inspects and removes it.
            self.assertEqual(self.upload_rpc(peer, reader, 'pkg_upload_begin',
                                             files=self.upload_inventory(files))
                             ['status'], 'ok')

    def test_read_only_listener_rejects_package_admin_calls(self):
        _, version, release = self.install_catalog_hello()
        self.start_host()
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            listing = self.rpc(peer, reader, 'tools/list')['result']['tools']
            self.assertEqual([tool['name'] for tool in listing], ['pkg_list'])
            identity = {'name': 'hello', 'version': version}
            for name in ('pkg_activate', 'pkg_deactivate'):
                result = self.rpc(peer, reader, 'tools/call', name=name,
                                  arguments=identity, _meta={'admin': True})
                self.assertEqual(result['error']['code'], -32602)
        self.assertFalse((release.parent / '.active').exists())

    def test_admin_admission_and_closed_request_schema(self):
        _, version, release = self.install_catalog_hello()
        self.start_host()
        self.local(b':mcp start-admin .\n:mcp status\n')
        self.output(b'mcp: on (package admin)\n')
        identity = {'name': 'hello', 'version': version}
        with self.connect() as peer:
            wrong_key = bytes([self.key[0] ^ 1]) + self.key[1:]
            peer.sendall(wrong_key + request('initialize', 1, **INIT) +
                         request('notifications/initialized') +
                         request('tools/call', 2, name='pkg_activate',
                                 arguments=identity))
            self.assert_closed(peer.recv)
        with self.admit() as peer, peer.makefile('rb') as reader:
            result = self.rpc(peer, reader, 'tools/call', name='pkg_activate',
                              arguments=identity)
            self.assertEqual(result['error']['code'], -32002)
            self.ready(peer, reader)
            peer.sendall(request('tools/call', name='pkg_activate',
                                 arguments=identity))
            listing = self.rpc(peer, reader, 'tools/list')['result']['tools']
            self.assertNotIn('hello', {tool['name'] for tool in listing})
            for arguments in ({}, {'name': 'hello'}, dict(identity, version=7),
                              dict(identity, path='/not-a-package'),
                              dict(identity, expose=True)):
                for name in ('pkg_activate', 'pkg_deactivate'):
                    result = self.rpc(peer, reader, 'tools/call', name=name,
                                      arguments=arguments)
                    self.assertEqual(result['error']['code'], -32602)
            result = self.rpc(peer, reader, 'tools/call', name='pkg_activate',
                              arguments=dict(identity, name='../hello'))
            self.assertEqual(result['result']['structuredContent'], {
                'status': 'invalid_request', 'committed': False,
                'restart_required': False,
            })
        self.assertFalse((release.parent / '.active').exists())
        self.local(b':mcp stop\n')
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            result = self.rpc(peer, reader, 'tools/call', name='pkg_activate',
                              arguments=identity)
            self.assertEqual(result['error']['code'], -32602)
        self.assertFalse((release.parent / '.active').exists())

    def test_admin_activation_preserves_catalog_route_on_restart_required(self):
        _, version, release = self.install_catalog_hello()
        self.ls_catalog()
        self.host.extend(['--load', 'hello'])
        self.start_host()
        self.local(b':mcp start-admin .\n:mcp status\n')
        self.output(b'mcp: on (package admin)\n')
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            result = self.rpc(peer, reader, 'tools/call', name='pkg_activate',
                              arguments={'name': 'hello', 'version': version})
            self.assertTrue(result['result']['isError'])
            self.assertEqual(result['result']['structuredContent'], {
                'status': 'restart_required', 'committed': False,
                'restart_required': True,
            })
            result = self.rpc(peer, reader, 'tools/call', name='hello')
            self.assertEqual(result['result']['content'][0]['text'],
                             'Hello, world!\n')
        self.assertFalse((release.parent / '.active').exists())

    def test_loaded_hello_uses_generated_input_schema(self):
        self.ls_catalog()
        self.start_host()
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            listing = self.rpc(peer, reader, 'tools/list')
            self.assertEqual([x['name'] for x in listing['result']['tools']],
                             ['pkg_list'])
            self.local(b':load hello\n:mcp status\n')
            self.output(b'mcp: on\n')
            listing = self.rpc(peer, reader, 'tools/list')
            tools = {x['name']: x for x in listing['result']['tools']}
            self.assertEqual(set(tools), {'pkg_list', 'hello'})
            schema = tools['hello']['inputSchema']
            self.assertEqual(schema['type'], 'object')
            self.assertFalse(schema['additionalProperties'])
            self.assertEqual(set(schema['properties']), {'name'})
            self.assertEqual(schema['properties']['name']['type'], 'string')
            self.assertFalse(schema.get('required', []))
            for fields, cli in (({}, b'hello\n'),
                                ({'name': 'Ada'}, b'hello --name Ada\n'),
                                ({'name': ''}, b'hello --name=\n')):
                self.local(cli)
                reply = self.rpc(peer, reader, 'tools/call', name='hello',
                                 arguments=fields)['result']
                self.assertFalse(reply.get('isError', False))
                self.output(reply['content'][0]['text'].encode())
            for fields in ({'name': 7}, {'help': True}):
                reply = self.rpc(peer, reader, 'tools/call', name='hello',
                                 arguments=fields)['result']
                self.assertTrue(reply['isError'])
            self.local(b':quit\n')
            self.assertEqual(self.child.wait(timeout=5), 0)

    def install_catalog_hello(self):
        catalog = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
        entry = next(p for p in json.loads(catalog.read_bytes())['packages']
                     if p['name'] == 'hello')
        version = entry['version']
        store = self.run_dir / '.mysh/pkgs'
        release = store / f'hello-{version}'
        result = subprocess.run(
            [ROOT / 'build/pkg-tests/native', 'install',
             catalog.parent / entry['path']], cwd=self.run_dir, env=self.env,
            capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout,
                         f'installed hello {version} {release}\n'.encode())
        self.assertFalse((store / '.active').exists())
        return catalog, version, release

    def test_nl_catalog_matches_read_only_mcp_across_route_changes(self):
        catalog, version, _ = self.install_catalog_hello()
        helper = self.run_dir / 'helper'
        helper.write_text(f'#!{sys.executable}\n'
                          'import sys\nfrom pathlib import Path\n'
                          "Path('snapshot').write_bytes(sys.stdin.buffer.read())\n"
                          "print('{\"name\":\"pkg_list\",\"arguments\":{}}')\n")
        helper.chmod(0o700)
        self.env['BNF_NL_HELPER'] = str(helper)
        self.host.extend(['--catalog', str(catalog), '--load', 'ls',
                          '--external', 'print=/usr/bin/printf'])
        self.start_host()
        (self.root / 'workspace').mkdir(mode=0o700)
        self.local(b':mcp start-admin . ../workspace\n:mcp status\n')
        self.output(b'mcp: on (package admin)\n')
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            identity = dict(name='hello', version=version)
            for action, expected in [(None, {'pkg_list', 'list_files'}),
                                     ('pkg_activate', {'pkg_list', 'list_files', 'hello'}),
                                     ('pkg_deactivate', {'pkg_list', 'list_files'})]:
                with self.subTest(action=action):
                    if action:
                        reply = self.rpc(peer, reader, 'tools/call', name=action,
                                         arguments=identity)
                        self.assertEqual(reply['result']['structuredContent']['status'], 'ok')
                    tools = self.rpc(peer, reader, 'tools/list')['result']['tools']
                    self.assertIn('pkg_activate', {tool['name'] for tool in tools})
                    ordinary = [tool for tool in tools if tool['name'] in expected]
                    self.assertEqual({tool['name'] for tool in ordinary}, expected)
                    self.local(b"@catalog\nno\nprint 'next\\n'\n")
                    self.output(b'next\n')
                    snapshot = json.loads((self.run_dir / 'snapshot').read_bytes())
                    self.assertEqual(snapshot, {'tools': ordinary})
            reply = self.rpc(peer, reader, 'tools/call', name='@',
                             arguments={'query': 'catalog'})
            self.assertEqual(reply['error']['code'], -32602)

    def test_exact_installed_use_survives_rejected_names(self):
        catalog, version, release = self.install_catalog_hello()
        # Rejected names must not consume the 64 observed session slots.
        rejected = ''.join(f'pkg use absent-{i} {version}\n' for i in range(64))
        script = (rejected + f'pkg use hello {version}\n'
                  'hello --name Ada\n:quit\n')
        result = self.run_local('--catalog', catalog, '--load', 'pkg',
                                data=script.encode())
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout,
                         f'Selected hello {version}\nHello, Ada!\n'.encode())
        selection = release.parent / '.active/hello'
        self.assertEqual(selection.read_text(), version)

    def test_exact_installed_use_survives_failed_installs(self):
        catalog, version, release = self.install_catalog_hello()
        fields = (('pkg.json', 'name'), ('metadata/commands.json', 'package'))
        commands = []
        for i in range(64):
            source = self.root / f'bad-{i}'
            shutil.copytree(release, source)
            (source / 'lib/hello.so').write_bytes(b'not an ELF object')
            for filename, key in fields:
                path = source / filename
                obj = json.loads(path.read_bytes())
                obj[key] = f'bad-{i}'
                path.write_text(json.dumps(obj))
            commands.append(f'pkg install {source}\n')
        commands.append(f'pkg use hello {version}\nhello --name Ada\n:quit\n')
        result = self.run_local('--catalog', catalog, '--load', 'pkg',
                                data=''.join(commands).encode())
        self.assertEqual(result.stderr.count(b'install rejected'), 64, result)
        self.assertEqual(result.stderr.count(b'file too short'), 64, result)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout,
                         f'Selected hello {version}\nHello, Ada!\n'.encode())

    def test_exact_installed_selection_controls_live_mcp_hello(self):
        catalog, version, release = self.install_catalog_hello()
        selection = release.parent / '.active/hello'

        def payload():
            return {path.relative_to(release): path.read_bytes()
                    for path in release.rglob('*') if path.is_file()}

        original = payload()
        self.auto_host('--catalog', catalog, '--load', 'pkg')
        run_dir = self.auto_endpoint()
        self.endpoint = run_dir / 'mcp.sock'
        self.key = (run_dir / 'relay.token').read_bytes()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)

            def tools():
                return self.rpc(peer, reader, 'tools/list')['result']['tools']

            def hello():
                return self.rpc(peer, reader, 'tools/call', name='hello',
                                arguments={'name': 'Ada'})

            unselected = tools()
            self.assertEqual([tool['name'] for tool in unselected],
                             ['pkg_list'])
            self.assertIn('error', hello())

            self.local(f'pkg use hello {version}\n:mcp status\n'.encode())
            self.output(f'Selected hello {version}\n'.encode())
            self.output(b'mcp: on\n')
            self.assertEqual(selection.read_text(), version)
            selected = selection.stat()
            available = tools()
            self.assertEqual({tool['name'] for tool in available},
                             {'pkg_list', 'hello'})
            greeting = hello()['result']
            self.assertFalse(greeting.get('isError', False))
            self.assertEqual(greeting['content'][0]['text'], 'Hello, Ada!\n')

            missing = '99.0.0' if version != '99.0.0' else '99.0.1'
            self.local(f'pkg use hello {missing}\n:mcp status\n'.encode())
            self.output(b'mcp: on\n')
            self.assertEqual(selection.read_text(), version)
            after = selection.stat()
            self.assertEqual(after.st_ino, selected.st_ino)
            self.assertEqual(after.st_ctime_ns, selected.st_ctime_ns)
            self.assertEqual(tools(), available)
            self.assertEqual(hello()['result'], greeting)

            self.local(b'pkg remove hello\n:mcp status\n')
            self.output(b'Removed hello (deactivated; '
                        b'immutable versions retained)\n')
            self.output(b'mcp: on\n')
            self.assertFalse(selection.exists())
            self.assertEqual(payload(), original)
            self.assertEqual(tools(), unselected)
            self.assertIn('error', hello())

        self.local(b'hello\n:quit\n')
        out, err = self.child.communicate(timeout=5)
        self.assertEqual(self.child.returncode, 127, err)
        self.assertEqual(out, b'')
        self.assertIn(b'pkg: selection rejected', err)
        self.assertIn(b'hello: unknown command', err)
        self.assertFalse(run_dir.exists())

    def run_local(self, *args, data=b''):
        return subprocess.run([*self.host, *args], input=data,
                              capture_output=True, cwd=self.run_dir,
                              env=self.env, timeout=5)

    def workspace_flags(self, path):
        proc = Path('/proc') / str(self.child.pid)
        selected = path.stat()
        flags = []
        for entry in (proc / 'fd').iterdir():
            info = entry.stat()
            if (info.st_dev, info.st_ino) == (selected.st_dev, selected.st_ino):
                text = (proc / 'fdinfo' / entry.name).read_text()
                line = next(line for line in text.splitlines()
                            if line.startswith('flags:'))
                flags.append(int(line.split()[1], 8))
        return flags

    def auto_host(self, *args):
        self.host = [PROGRAM, *args]
        self.env['TMPDIR'] = str(self.root)
        self.start_host()

    def auto_endpoint(self, parent=None):
        self.local(b':mcp status\n:mcp endpoint\n')
        self.output(b'mcp: on\n')
        stream = self.child.stdout
        self.assertTrue(select.select([stream], [], [], 5)[0])
        run_dir = Path(os.fsdecode(stream.readline().rstrip(b'\n')))
        self.assertEqual(run_dir.parent, parent or self.root)
        self.assertEqual(run_dir.stat().st_mode & 0o7777, 0o700)
        self.assertEqual(run_dir.stat().st_uid, os.geteuid())
        sock = (run_dir / 'mcp.sock').lstat()
        self.assertTrue(stat.S_ISSOCK(sock.st_mode))
        self.assertEqual(stat.S_IMODE(sock.st_mode), 0o600)
        info = (run_dir / 'relay.token').lstat()
        self.assertTrue(stat.S_ISREG(info.st_mode))
        self.assertEqual(stat.S_IMODE(info.st_mode), 0o600)
        self.assertEqual(info.st_size, 32)
        return run_dir

    def test_default_listener_starts_without_manual_provisioning(self):
        self.auto_host()
        run_dir = self.auto_endpoint()
        self.local(b':mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertFalse(run_dir.exists())

    def test_default_listener_is_removed_on_eof(self):
        self.auto_host()
        run_dir = self.auto_endpoint()
        self.child.stdin.close()
        self.child.stdin = None
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(run_dir.exists())

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_default_listener_is_removed_on_direct_process_exit(self):
        self.host = self.fault_host()[:1]
        self.env.update(TMPDIR=str(self.root), AISHELL_FAULT='mcp-process-exit')
        self.start_host()
        deadline = time.monotonic() + 5
        while True:
            live = [p for p in self.root.glob('am-*/mcp.sock') if p.is_socket()]
            if live:
                break
            self.assertIsNone(self.child.poll(), 'host exited before bind')
            self.assertLess(time.monotonic(), deadline, 'no active listener')
            time.sleep(0.01)
        self.assertEqual(len(live), 1)
        run_dir = live[0].parent
        self.assertTrue((run_dir / 'relay.token').is_file())
        self.child.stdin.write(b'\n')
        _, err = self.child.communicate(timeout=5)
        self.assertEqual(self.child.returncode, 42, err)
        self.assertEqual(err.splitlines(), [b'aishell: MCP service started',
                                            b'aishell: MCP service stopped'])
        self.assertFalse(run_dir.exists(), 'owned runtime directory survived')

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_child_exit_preserves_parent_listener(self):
        self.host = self.fault_host()[:1]
        self.env.update(TMPDIR=str(self.root), AISHELL_FAULT='mcp-child-exit')
        self.start_host()
        run_dir = self.auto_endpoint()
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(run_dir.exists())

    def test_default_listener_uses_private_subdir_in_deep_home(self):
        home = self.root / ('h' * 120)
        home.mkdir(mode=0o700)
        home.chmod(0o2700)
        self.env['HOME'] = str(home)
        self.host = [PROGRAM]
        self.start_host()
        run_dir = self.auto_endpoint(home)
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(run_dir.exists())

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_default_listener_removes_run_dir_after_bind_fault(self):
        self.host = self.fault_host()[:1]
        self.env['TMPDIR'] = str(self.root)
        for fault in ('mcp-listen', 'mcp-bound-stat'):
            with self.subTest(fault=fault):
                self.env['AISHELL_FAULT'] = fault
                result = self.run_local(data=b':mcp status\n:quit\n')
                self.assertEqual(result.returncode, 0, result)
                self.assertEqual(result.stdout, b'mcp: off\n')
                self.assertTrue(result.stderr.endswith(
                    b'aishell: cannot start MCP service\n'), result)
                self.assertNotIn(b'MCP service started', result.stderr)
                self.assertNotIn(b'MCP service stopped', result.stderr)
                self.assertEqual(list(self.root.iterdir()), [self.run_dir])

    def test_default_listener_leaves_no_socket_when_fds_are_exhausted(self):
        def limited():
            # Stdio, parent, run dir, token, and listener fit; a probe does not.
            resource.setrlimit(resource.RLIMIT_NOFILE, (7, 7))

        self.env['TMPDIR'] = str(self.root)
        result = subprocess.run([PROGRAM], input=b':mcp status\n:quit\n',
                                capture_output=True, cwd=self.run_dir,
                                env=self.env, timeout=5, preexec_fn=limited)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout, b'mcp: off\n')
        self.assertEqual(list(self.root.iterdir()), [self.run_dir])

    def test_default_listener_preserves_replaced_relay_file(self):
        self.auto_host()
        run_dir = self.auto_endpoint()
        (run_dir / 'relay.token').rename(run_dir / 'original-file')
        replacement = run_dir / 'relay.token'
        replacement.write_bytes(b'not owned by the endpoint')
        self.local(b':mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertFalse((run_dir / 'mcp.sock').exists())
        self.assertTrue(replacement.is_file(), 'stop removed the replacement')
        self.assertEqual(replacement.read_bytes(), b'not owned by the endpoint')

    def test_default_listener_rejects_unpublishable_run_path(self):
        self.host = [PROGRAM]
        path = self.root
        flags = os.O_RDONLY | os.O_DIRECTORY
        fd = os.open(path, flags)
        try:
            part = 'p' * 150
            while len(os.fsencode(path)) <= 4096:
                os.mkdir(part, mode=0o700, dir_fd=fd)
                child = os.open(part, flags, dir_fd=fd)
                os.close(fd)
                fd = child
                path /= part
            self.env['TMPDIR'] = str(path)
            result = self.run_local(data=b':mcp status\n:quit\n')
            self.assertEqual(result.returncode, 0, result)
            self.assertEqual(result.stdout, b'mcp: off\n')
            self.assertEqual(os.listdir(fd), [])
        finally:
            os.close(fd)

    def test_default_listener_cleans_directory_without_owner_read(self):
        # Linux default ACL: owner wx, group and other none.
        acl = struct.pack('<I', 2) + b''.join(
            struct.pack('<HHI', tag, perms, 0xffffffff)
            for tag, perms in ((1, 3), (4, 0), (32, 0)))
        try:
            os.setxattr(self.root, 'system.posix_acl_default', acl)
        except OSError as exc:
            if exc.errno == errno.EOPNOTSUPP:
                self.skipTest('runtime filesystem does not support ACLs')
            raise
        self.host = [PROGRAM]
        self.env['TMPDIR'] = str(self.root)
        result = self.run_local(data=b':mcp status\n:quit\n')
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout, b'mcp: off\n')
        self.assertEqual(list(self.root.iterdir()), [self.run_dir])
        self.assertEqual(result.stderr, b'aishell: cannot start MCP service\n')

    def test_default_listener_rejects_symlink_parent_without_cli_failure(self):
        self.host = [PROGRAM]
        link = self.root / 'alias'
        link.symlink_to(self.run_dir, target_is_directory=True)
        self.env['TMPDIR'] = str(link)
        result = self.run_local(data=b':mcp status\n:loaded --json\n:quit\n')
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stderr, b'aishell: cannot start MCP service\n')
        self.assertEqual(result.stdout,
                         b'mcp: off\n{"schema_version":1,"packages":[]}\n')
        self.assertEqual(list(self.run_dir.iterdir()), [self.token])

    def test_no_mcp_skips_automatic_start(self):
        self.env['TMPDIR'] = str(self.root / 'missing')
        result = self.run_local(data=b':mcp status\n:loaded --json\n:quit\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        self.assertTrue(result.stdout.startswith(b'mcp: off\n'), result)
        self.assertFalse(self.endpoint.exists())
        for args, data in (((':mcp', 'status'), b''),
                           ((), b':mcp status | :loaded\n')):
            result = self.run_local(*args, data=data)
            self.assertEqual(result.returncode, 2, result)
            self.assertEqual(result.stdout, b'')

    def test_non_loop_invocations_do_not_attempt_mcp_startup(self):
        self.host = [PROGRAM]
        self.env['TMPDIR'] = str(self.root / 'missing')
        for arg in ('--help', '--loaded-json', '--available-json'):
            with self.subTest(arg=arg):
                result = self.run_local(arg)
                self.assertEqual(result.returncode, 0, result)
                self.assertEqual(result.stderr, b'')
        result = self.run_local('no-such-command')
        self.assertEqual(result.returncode, 127, result)
        self.assertEqual(result.stderr,
                         b'main: no-such-command: unknown command\n')

    def test_local_stop_and_exit_remove_owned_socket(self):
        self.start_host()
        self.start_service()
        mode = self.endpoint.lstat().st_mode
        self.assertTrue(stat.S_ISSOCK(mode))
        self.assertEqual(stat.S_IMODE(mode), 0o600)
        self.local(b':mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertFalse(self.endpoint.exists())
        self.start_service()
        assert self.child.stdin is not None
        self.child.stdin.close()
        self.child.stdin = None
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())
        self.assertEqual(self.token.read_bytes(), self.key)

    def test_workspace_is_pinned_read_only_until_stop(self):
        selected = self.root / 'work space'
        selected.mkdir(mode=0o700)
        (selected / 'sentinel').write_bytes(b'unchanged')
        selected.chmod(0o500)
        self.start_host()
        self.start_service()  # The old form must not take a workspace.
        self.assertEqual(len(self.workspace_flags(self.run_dir)), 1)
        self.assertEqual(self.workspace_flags(selected), [])
        self.local(b':mcp stop\n:mcp start . "../work space"\n:mcp status\n')
        self.output(b'mcp: on\n')
        self.assertEqual(stat.S_IMODE(selected.stat().st_mode), 0o500)
        pinned = self.root / 'pinned'
        selected.rename(pinned)
        selected.mkdir(mode=0o700)
        flags, = self.workspace_flags(pinned)
        self.assertEqual(flags & os.O_ACCMODE, os.O_RDONLY)
        self.assertFalse(flags & os.O_PATH)
        self.assertTrue(flags & os.O_CLOEXEC)
        self.assertEqual(self.workspace_flags(selected), [])
        self.local(b':mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertEqual(self.workspace_flags(pinned), [])
        self.assertEqual([entry.name for entry in pinned.iterdir()], ['sentinel'])
        self.assertEqual((pinned / 'sentinel').read_bytes(), b'unchanged')

    def test_workspace_rejects_overlap_before_binding(self):
        (self.run_dir / 'nested').mkdir()
        self.start_host()
        for path in ('.', '..', 'nested/../nested'):
            with self.subTest(path=path):
                self.local(b':mcp stop\n' +
                           f':mcp start . {path}\n:mcp status\n'.encode())
                self.output(b'mcp: off\n')
                self.assertFalse(self.endpoint.exists())
                self.assertEqual(self.workspace_flags(self.run_dir / path), [])
                self.assertEqual(self.workspace_flags(self.run_dir), [])
        self.start_service()

    def test_workspace_rejects_invalid_directories(self):
        work = self.root / 'work'
        work.mkdir()
        (work / 'sub').mkdir()
        (self.root / 'link').symlink_to(work, target_is_directory=True)
        (self.root / 'file').write_bytes(b'fixture')
        (self.root / 'unreadable').mkdir(mode=0o000)
        for arg in ('""', '../missing', '../file', '../link', '../link/sub',
                    '../unreadable'):
            with self.subTest(arg=arg):
                result = self.run_local(data=f':mcp start . {arg}\n'.encode())
                self.assertEqual(result.returncode, 1, result)
                self.assertEqual(result.stdout, b'')
                self.assertFalse(self.endpoint.exists())

    def test_workspace_survives_cwd_change_without_ls_provider(self):
        self.home = self.root  # Private catalog from the existing test fixture.
        entry = test_empty_host.EmptyHost.bundle(
            self, 'move-cwd', ('move-cwd',),
            run_body='return argc != 2 || chdir(argv[1]);')
        catalog = test_empty_host.EmptyHost.catalog(self, [entry])
        self.host.extend(['--catalog', str(catalog), '--load', 'move-cwd'])
        work = self.root / 'work'
        work.mkdir()
        self.start_host()
        self.local(b':mcp start . ../work\n:mcp status\n')
        self.output(b'mcp: on\n')
        self.local(b'move-cwd ..\n:mcp status\n')
        self.output(b'mcp: on\n')
        cwd = Path('/proc') / str(self.child.pid) / 'cwd'
        self.assertTrue(cwd.samefile(self.root))
        self.assertEqual(len(self.workspace_flags(work)), 1)
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            peer.sendall(request('tools/list', 2) + request(
                'tools/call', 3, name='list_files', arguments={}))
            tools = json.loads(reader.readline())['result']['tools']
            self.assertEqual([tool['name'] for tool in tools], ['pkg_list'])
            self.assertEqual(json.loads(reader.readline())['error']['code'],
                             -32602)
            self.local(b':quit\n')
            self.assert_closed(peer.recv)
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())

    def test_list_files_discovery_requires_workspace_and_loaded_provider(self):
        self.ls_catalog()
        work = self.root / 'work'
        work.mkdir()
        self.start_host()
        self.local(b':mcp start . ../work\n:mcp status\n')
        self.output(b'mcp: on\n')
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            listing = self.rpc(peer, reader, 'tools/list')
            self.assertEqual([t['name'] for t in listing['result']['tools']],
                             ['pkg_list'])
            denied = self.rpc(peer, reader, 'tools/call', name='list_files')
            self.assertEqual(denied['error']['code'], -32602)
            self.local(b':load ls\n:mcp status\n')
            self.output(b'mcp: on\n')
            listing = self.rpc(peer, reader, 'tools/list')
            tools = listing['result']['tools']
            self.assertEqual([t['name'] for t in tools],
                             ['pkg_list', 'list_files'])
            files = tools[1]
            self.assertEqual(files['inputSchema']['type'], 'object')
            self.assertIs(files['inputSchema']['additionalProperties'], False)
            self.assertEqual(files['inputSchema']['properties']['path']['type'],
                             'string')
            self.assertNotIn('path', files['inputSchema'].get('required', []))
            self.assertIs(files['annotations']['readOnlyHint'], True)
            name = 'name " \\ \n \u2603'
            (work / name).write_bytes(b'abc')
            os.utime(work / name, (100, 100))
            (work / '.hidden').touch()
            (work / 'link').symlink_to(name)
            (work / 'dir').mkdir()
            expected = [
                {'name': n, 'type': kind, 'size': (work / n).lstat().st_size,
                 'mtime': (work / n).lstat().st_mtime_ns // 10**9}
                for n, kind in [('dir', 'directory'), ('link', 'symlink'),
                                (name, 'regular')]
            ]
            self.local(b'ls --json ../work\n')
            self.assertTrue(select.select([self.child.stdout], [], [], 5)[0])
            self.assertEqual(json.loads(self.child.stdout.readline()), expected)
            result = self.rpc(peer, reader, 'tools/call', name='list_files')
            self.assert_file_rows(result, expected)
            self.assert_file_rows(self.rpc(peer, reader, 'tools/call',
                                           name='list_files', arguments={}),
                                  expected)
        self.local(b':mcp stop\n')
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            listing = self.rpc(peer, reader, 'tools/list')
            self.assertEqual([t['name'] for t in listing['result']['tools']],
                             ['pkg_list'])
            denied = self.rpc(peer, reader, 'tools/call', name='list_files')
            self.assertEqual(denied['error']['code'], -32602)

    def test_list_files_requires_opt_in_not_just_ls_command_name(self):
        self.home = self.root
        entry = test_empty_host.EmptyHost.bundle(
            self, 'ls', ('ls',), run_body='(void)argv; return argc != 1;')
        catalog = test_empty_host.EmptyHost.catalog(self, [entry])
        self.host.extend(['--catalog', str(catalog), '--load', 'ls'])
        (self.root / 'work').mkdir()
        self.start_host()
        self.local(b':mcp start . ../work\n:mcp status\n')
        self.output(b'mcp: on\n')
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            listing = self.rpc(peer, reader, 'tools/list')
            self.assertEqual([t['name'] for t in listing['result']['tools']],
                             ['pkg_list'])
            denied = self.rpc(peer, reader, 'tools/call', name='list_files')
            self.assertEqual(denied['error']['code'], -32602)

    def assert_file_rows(self, reply, rows):
        self.assertIn('result', reply)
        result = reply['result']
        self.assertFalse(result.get('isError', False))
        self.assertEqual(result['structuredContent'], {'rows': rows})
        (text,) = result['content']
        self.assertEqual(text['type'], 'text')
        self.assertEqual(json.loads(text['text']), result['structuredContent'])

    def start_list_files(self):
        self.ls_catalog()
        self.host.extend(['--load', 'ls'])
        work = self.root / 'work'
        work.mkdir()
        self.start_host()
        self.local(b':mcp start . ../work\n:mcp status\n')
        self.output(b'mcp: on\n')
        return work

    def assert_files_error(self, reply, message):
        self.assertIn('result', reply)
        result = reply['result']
        self.assertEqual(set(result), {'isError', 'content'})
        self.assertIs(result['isError'], True)
        (text,) = result['content']
        self.assertEqual(text['type'], 'text')
        self.assertIn(message, text['text'])

    def test_list_files_uses_pinned_workspace_and_fresh_nested_cursor(self):
        work = self.start_list_files()
        pinned = work.rename(self.root / 'pinned')
        work.mkdir()
        (work / 'other').touch()
        sub = pinned / 'nest/sub'
        sub.mkdir(parents=True)
        file = sub / 'payload'
        file.write_bytes(b'only metadata')
        os.utime(file, (-1, -1))
        before = file.stat()
        rows = [{'name': 'payload', 'type': 'regular', 'size': before.st_size,
                 'mtime': -1}]
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            before_fds = self.workspace_flags(sub)
            for path in ('./nest//sub/', 'nest/sub'):
                reply = self.rpc(peer, reader, 'tools/call', name='list_files',
                                 arguments={'path': path})
                self.assert_file_rows(reply, rows)
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})
            self.assertEqual(before_fds, [])
            self.assertEqual(self.workspace_flags(sub), before_fds)
        after = file.stat()
        self.assertEqual([before.st_ino, before.st_mode, before.st_ctime_ns,
                          before.st_mtime_ns, before.st_size],
                         [after.st_ino, after.st_mode, after.st_ctime_ns,
                          after.st_mtime_ns, after.st_size])
        self.assertEqual(file.read_bytes(), b'only metadata')
        self.assertEqual(sorted(p.name for p in sub.iterdir()), ['payload'])

    def test_list_files_rejects_invalid_arguments_and_non_directories(self):
        work = self.start_list_files()
        sub = work / 'sub'
        sub.mkdir()
        (work / 'link').symlink_to(sub.name, target_is_directory=True)
        (work / 'file').touch()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            for args in ({'path': None}, {'path': []}, {'path': True},
                         {'path': ''}, {'path': str(sub)}, {'path': '..'},
                         {'path': 'sub/../sub'}, {'all': True}):
                with self.subTest(args=args):
                    self.assert_files_error(self.rpc(
                        peer, reader, 'tools/call', name='list_files',
                        arguments=args), 'relative directory path')
            for path in ('link', 'link/sub', 'file', 'missing'):
                self.assert_files_error(self.rpc(
                    peer, reader, 'tools/call', name='list_files',
                    arguments={'path': path}), 'Cannot read')

    def test_list_files_limits_and_invalid_encoding_discard_rows(self):
        work = self.start_list_files()
        scans = work / 'scans'
        scans.mkdir()
        for i in range(254):
            (scans / f'.hidden{i}').touch()
        long = work / 'long'
        long.mkdir()
        for i in range(60):
            (long / (str(i) + 'a' * 240)).touch()
        encoding = work / 'encoding'
        encoding.mkdir()
        (encoding / 'good').touch()
        fd = os.open(os.fsencode(encoding) + b'/\xff',
                     os.O_CREAT | os.O_WRONLY | os.O_EXCL, 0o600)
        os.close(fd)
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)

            def call(path):
                return self.rpc(peer, reader, 'tools/call', name='list_files',
                                arguments={'path': path})

            self.assert_file_rows(call('scans'), [])
            (scans / '.extra').touch()
            self.assert_files_error(call('scans'), 'work limit')
            self.assert_files_error(call('long'), 'byte limit')
            self.assert_files_error(call('encoding'), 'UTF-8')
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})

    def test_workspace_cannot_be_replaced_while_running(self):
        work = self.root / 'work'
        other = self.root / 'other'
        work.mkdir()
        other.mkdir()
        self.start_host()
        self.local(b':mcp start . ../work\n:mcp status\n')
        self.output(b'mcp: on\n')
        inode = self.endpoint.stat().st_ino
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.local(b':mcp start . ../other\n:mcp status\n')
            self.output(b'mcp: on\n')
            self.assertEqual(self.endpoint.stat().st_ino, inode)
            self.assertEqual(len(self.workspace_flags(work)), 1)
            self.assertEqual(self.workspace_flags(other), [])
            peer.sendall(request('ping', 2))
            self.assertEqual(json.loads(reader.readline())['id'], 2)
            self.local(b':mcp stop\n:mcp status\n')
            self.output(b'mcp: off\n')
            self.assert_closed(peer.recv)
        self.local(f':mcp start . "{other}"\n:mcp status\n'.encode())
        self.output(b'mcp: on\n')
        self.assertEqual(self.workspace_flags(work), [])
        self.assertEqual(len(self.workspace_flags(other)), 1)

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_workspace_closed_on_failed_listen(self):
        work = self.root / 'work'
        work.mkdir()
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = 'mcp-listen'
        self.start_host()
        self.local(b':mcp start . ../work\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertEqual(self.workspace_flags(work), [])
        self.assertEqual(self.workspace_flags(self.run_dir), [])
        self.assertFalse(self.endpoint.exists())

    def test_stop_removes_owned_socket_after_chmod(self):
        self.start_host()
        self.start_service()
        self.endpoint.chmod(0o400)
        self.local(b':mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertFalse(self.endpoint.exists(), 'stop left the owned socket')
        self.start_service()
        self.local(b':mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.assertFalse(self.endpoint.exists())

    def test_start_does_not_need_a_free_fd_after_binding(self):
        def limited():
            # The private directory and listener fit; a third fd does not.
            resource.setrlimit(resource.RLIMIT_NOFILE, (5, 5))

        result = subprocess.run(self.host, input=b':mcp start .\n:quit\n',
                                capture_output=True, cwd=self.run_dir,
                                env=self.env, timeout=5, preexec_fn=limited)
        self.assertFalse(self.endpoint.exists(), 'start left a stale socket')
        self.assertEqual(result.returncode, 0, result.stderr)

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_failed_listen_removes_bound_socket(self):
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = 'mcp-listen'
        result = self.run_local(data=b':mcp start .\n')
        self.assertEqual(result.returncode, 1, result)
        self.assertFalse(self.endpoint.exists())
        self.assertEqual(self.token.read_bytes(), self.key)

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_failed_bound_socket_stat_preserves_unverified_leaf(self):
        self.host = self.fault_host()
        self.env['AISHELL_FAULT'] = 'mcp-bound-stat'
        result = self.run_local(data=b':mcp start .\n')
        self.assertEqual(result.returncode, 1, result)
        self.assertTrue(self.endpoint.is_socket(), 'unverified leaf removed')
        self.assertIn(b'aishell: cannot confirm MCP socket cleanup\n',
                      result.stderr)

    def test_start_rejects_untrusted_paths_and_preserves_existing_entry(self):
        def reject(directory='.'):
            result = self.run_local(data=f':mcp start {directory}\n'.encode())
            self.assertEqual(result.returncode, 1, result)
            self.assertEqual(result.stdout, b'')

        self.run_dir.chmod(0o750)
        reject()
        self.run_dir.chmod(0o700)
        link = self.run_dir / 'link'
        link.symlink_to(self.run_dir, target_is_directory=True)
        reject('link')
        (self.run_dir / 'a').mkdir()
        reject('link/a')
        self.token.chmod(0o640)
        reject()
        self.token.chmod(0o600)
        self.token.unlink()
        reject()
        self.token.symlink_to('other')
        (self.run_dir / 'other').write_bytes(self.key)
        (self.run_dir / 'other').chmod(0o600)
        reject()
        self.token.unlink()
        for size in (31, 33):
            self.token.write_bytes(os.urandom(size))
            self.token.chmod(0o600)
            reject()
        self.assertFalse(self.endpoint.exists())
        self.token.write_bytes(self.key)
        self.endpoint.write_bytes(b'preserve')
        before = self.endpoint.stat()
        reject()
        self.assertEqual(self.endpoint.stat().st_ino, before.st_ino)
        self.assertEqual(self.endpoint.read_bytes(), b'preserve')

    def test_private_admission_precedes_protocol(self):
        self.start_host()
        self.start_service()
        for data in (bytes(byte ^ 255 for byte in self.key),
                     request('initialize', 1, **INIT), b''):
            with self.connect() as peer:
                peer.sendall(data)
                peer.shutdown(socket.SHUT_WR)
                self.assert_closed(peer.recv)
        with self.connect() as peer:
            peer.sendall(self.key[:11])
            self.assertFalse(select.select([peer], [], [], 0.05)[0])
            peer.sendall(self.key[11:])
            self.assertEqual(peer.recv(1), b'\x01')
            with self.connect() as additional:
                self.assert_closed(additional.recv)

    def test_background_completion_keeps_one_local_peer_responsive(self):
        worker = self.run_dir / 'gate'
        worker.write_text(
            '#!/usr/bin/python3\n'
            'from pathlib import Path\n'
            'import time\n'
            'print("READY", flush=True)\n'
            'until = time.monotonic() + 10\n'
            'while not Path("release").exists():\n'
            '    if time.monotonic() >= until: raise SystemExit(99)\n'
            '    time.sleep(0.01)\n'
            'raise SystemExit(7)\n')
        worker.chmod(0o700)
        self.host.extend(['--external', f'gate={worker}'])
        self.start_host()
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            tools = self.rpc(peer, reader, 'tools/list')['result']
            self.diagnostic(b'aishell: MCP service started\n')
            self.diagnostic(b'aishell: MCP peer admitted\n')
            self.diagnostic(b'aishell: MCP session ready\n')
            self.local(b'gate &\n:mcp status\n')
            stream = self.child.stderr
            self.assertTrue(select.select([stream], [], [], 5)[0])
            started = stream.readline()
            self.assertRegex(started, rb'^aishell: \[\d+\] started\n$')
            self.assertTrue(select.select([self.child.stdout], [], [], 5)[0])
            lines = {self.child.stdout.readline()}
            self.assertTrue(select.select([self.child.stdout], [], [], 5)[0])
            lines.add(self.child.stdout.readline())
            self.assertEqual(lines, {b'READY\n', b'mcp: on\n'})
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})
            with self.connect() as additional:
                self.assert_closed(additional.recv)
            (self.run_dir / 'release').touch()
            self.assertTrue(select.select([stream], [], [], 5)[0])
            self.assertEqual(stream.readline(),
                             started.replace(b'started', b'done (7)'))
            self.assertEqual(self.rpc(peer, reader, 'tools/list')['result'],
                             tools)
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())

    def test_split_and_joined_frames_use_one_live_session(self):
        self.start_host()
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            init = request('initialize', 'split 名', **INIT)
            unicode_at = init.index('名'.encode())
            peer.sendall(init[:unicode_at + 1])
            self.assertFalse(select.select([peer], [], [], 0.05)[0])
            peer.sendall(init[unicode_at + 1:] + request(
                'notifications/initialized', extension='ok') + request(
                'tools/list', 9007199254740993) + request(
                'tools/call', 3, name='pkg_list', arguments={}))
            self.assertEqual(json.loads(reader.readline())['id'], 'split 名')
            listing = json.loads(reader.readline())
            self.assertEqual(listing['id'], 9007199254740993)
            self.assertEqual([t['name'] for t in listing['result']['tools']],
                             ['pkg_list'])
            call = json.loads(reader.readline())
            self.assertEqual(call['id'], 3)
            self.assertEqual(call['result']['structuredContent'],
                             {'rows': []})
            self.assertFalse((self.run_dir / '.mysh').exists())
            self.local(b':mcp status\n')
            self.output(b'mcp: on\n')
            peer.sendall(request('ping', 4))
            self.assertEqual(json.loads(reader.readline())['id'], 4)
            peer.shutdown(socket.SHUT_WR)
            self.assertEqual(reader.read(), b'')

    def test_operational_log_reports_lifecycle_without_peer_data(self):
        self.key = b'private-admission-token-for-test'
        self.token.write_bytes(self.key)
        self.start_host()
        self.local(b':mcp timeout 500\n')
        self.start_service()
        with self.connect() as peer:
            peer.sendall(b'!' * len(self.key))
            self.assert_closed(peer.recv)
        with self.connect() as peer:
            self.assert_closed(peer.recv)
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            ident = 'private-request-id-for-test'
            peer.sendall(request('ping', ident))
            self.assertEqual(json.loads(reader.readline())['id'], ident)
            peer.shutdown(socket.SHUT_WR)
            self.assert_closed(reader.read)
        self.local(b':mcp stop\n:mcp stop\n:mcp status\n')
        self.output(b'mcp: off\n')
        self.local(b':quit\n')
        out, errors = self.child.communicate(timeout=5)
        self.assertEqual((self.child.returncode, out), (0, b''))
        self.assertFalse(self.endpoint.exists())
        self.assertNotIn(self.key, errors)
        self.assertNotIn(b'!' * len(self.key), errors)
        self.assertNotIn(ident.encode(), errors)
        self.assertNotIn(os.fsencode(self.run_dir), errors)
        self.assertEqual(errors.splitlines(), [
            b'aishell: MCP service started',
            b'aishell: MCP peer closed (admission rejected)',
            b'aishell: MCP peer closed (timeout)',
            b'aishell: MCP peer admitted',
            b'aishell: MCP session ready',
            b'aishell: MCP peer closed (EOF)',
            b'aishell: MCP service stopped',
        ])

    def test_operational_log_does_not_wait_for_stderr_pipe(self):
        read_fd, write_fd = os.pipe()
        self.addCleanup(os.close, read_fd)
        self.addCleanup(os.close, write_fd)
        block = b'x' * os.fpathconf(write_fd, 'PC_PIPE_BUF')
        os.set_blocking(write_fd, False)
        with self.assertRaises(BlockingIOError):
            while True:
                os.write(write_fd, block)
        os.set_blocking(write_fd, True)
        self.start_host(stderr=write_fd)
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})
            self.local(b':mcp stop\n:mcp status\n')
            self.output(b'mcp: off\n')
            self.assert_closed(reader.read)
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())
        self.assertTrue(os.get_blocking(write_fd))

    def test_operational_log_survives_closed_stderr_pipe(self):
        read_fd, write_fd = os.pipe()
        self.addCleanup(os.close, write_fd)
        os.close(read_fd)
        self.start_host(stderr=write_fd)
        self.start_service()
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())

    @unittest.skipUnless('AISHELL_FAULT_PROGRAM' in os.environ,
                         'needs the fault-linked host')
    def test_operational_log_does_not_keep_stderr_reader(self):
        reader, writer = os.pipe()
        self.addCleanup(os.close, writer)
        self.host = self.fault_host()
        self.env['AISHELL_MCP_LOG_READER'] = str(reader)
        try:
            self.start_host(stderr=writer, pass_fds=(reader,))
        finally:
            os.close(reader)
        self.local(b':mcp start .\n:mcp status\n')
        self.output(b'stderr has no reader\n')
        self.output(b'mcp: on\n')
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertTrue(os.get_blocking(writer))
        self.assertFalse(self.endpoint.exists())

    def test_operational_log_does_not_stop_background_terminal(self):
        master, slave = pty.openpty()
        self.addCleanup(os.close, slave)
        self.addCleanup(os.close, master)
        tty.setraw(slave)
        attrs = termios.tcgetattr(slave)
        attrs[3] |= termios.TOSTOP
        termios.tcsetattr(slave, termios.TCSANOW, attrs)
        # Keep a foreground parent in the same session: an orphaned group
        # would not stop on SIGTTOU. Only stderr uses the terminal.
        launcher = '''
import fcntl, os, signal, sys, termios

def expire(*args):
    raise TimeoutError('background host did not exit')

os.setsid()
fcntl.ioctl(2, termios.TIOCSCTTY, 0)
signal.signal(signal.SIGTTOU, signal.SIG_DFL)
signal.pthread_sigmask(signal.SIG_UNBLOCK, {signal.SIGTTOU})
pid = os.fork()
if pid == 0:
    os.setpgid(0, 0)
    os.execv(sys.argv[1], sys.argv[1:])
signal.signal(signal.SIGALRM, expire)
signal.alarm(4)
reaped = False
try:
    _, status = os.waitpid(pid, os.WUNTRACED)
    if os.WIFSTOPPED(status):
        print('background host stopped: ' + signal.Signals(os.WSTOPSIG(status)).name,
              flush=True)
        sys.exit(1)
    reaped = True
    sys.exit(os.waitstatus_to_exitcode(status))
finally:
    signal.alarm(0)
    if not reaped:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
'''
        self.host = [sys.executable, '-I', '-B', '-c', launcher, *self.host]
        self.start_host(stderr=slave)
        self.start_service()
        self.local(b':mcp stop\n:mcp status\n:quit\n')
        self.output(b'mcp: off\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())
        self.assertTrue(os.get_blocking(slave))
        expected = b'aishell: MCP service started\naishell: MCP service stopped\n'
        actual = bytearray()
        while len(actual) < len(expected):
            self.assertTrue(select.select([master], [], [], 5)[0])
            actual.extend(os.read(master, 4096))
        self.assertEqual(actual, expected)

    def test_operator_timeout_bounds_admission(self):
        self.start_host()
        self.local(b':mcp timeout 250\n')
        self.start_service()
        with self.connect() as peer:
            peer.settimeout(1.5)
            self.assert_closed(peer.recv)
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})

    def test_operator_timeout_bounds_initialization(self):
        self.start_host()
        self.local(b':mcp timeout 250\n')
        self.start_service()
        with self.admit() as peer:
            peer.settimeout(1.5)
            self.assert_closed(peer.recv)

    def test_operator_timeout_bounds_partial_frame(self):
        self.start_host()
        self.local(b':mcp timeout 250\n')
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.assertEqual(self.rpc(peer, reader, 'ping')['result'], {})
            peer.sendall(b'{')
            peer.settimeout(1.5)
            self.assert_closed(peer.recv)

    def test_operator_timeout_is_process_local_and_requires_stop(self):
        self.start_host()
        self.local(b':mcp timeout\n')
        self.output(b'mcp: timeout 3000 ms\n')
        self.local(b':mcp timeout 1\n:mcp timeout\n')
        self.output(b'mcp: timeout 1 ms\n')
        self.local(b':mcp timeout 250\n')
        self.start_service()
        self.local(b':mcp timeout 1000\n:mcp timeout\n')
        self.output(b'mcp: timeout 250 ms\n')
        self.local(b':mcp stop\n:mcp timeout\n')
        self.output(b'mcp: timeout 250 ms\n')
        self.local(b':mcp timeout 3000\n:mcp timeout\n')
        self.output(b'mcp: timeout 3000 ms\n')
        self.local(b':mcp timeout 250\n:quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertIn(b'stop MCP before changing its timeout',
                      self.child.stderr.read())
        self.start_host()
        self.local(b':mcp timeout\n')
        self.output(b'mcp: timeout 3000 ms\n')

    def test_operator_timeout_rejects_invalid_values_without_change(self):
        self.start_host()
        self.local(b':mcp timeout 500\n')
        invalid = (b"''", b'0', b'3001', b'-1', b'+1', b'0x1', b'1ms',
                   b"'1 '", b'99999999999999999999999999')
        for value in invalid:
            with self.subTest(value=value):
                self.local(b':mcp timeout ' + value + b'\n:mcp timeout\n')
                self.output(b'mcp: timeout 500 ms\n')
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertEqual(self.child.stderr.read().splitlines(),
                         [b'aishell: MCP timeout must be 1 to 3000 ms'] *
                         len(invalid))

    def test_frame_limit_and_truncated_eof(self):
        self.start_host()
        self.start_service()
        frame = request('ping', 2).rstrip(b'\n').ljust(4096)
        for tail in (b'\n', b' \n', b''):
            with self.admit() as peer, peer.makefile('rb') as reader:
                self.ready(peer, reader)
                peer.sendall(frame + tail)
                peer.shutdown(socket.SHUT_WR)
                if tail == b'\n':
                    self.assertEqual(json.loads(reader.readline())['id'], 2)
                self.assert_closed(reader.read)

    def test_admission_handshake_and_partial_frame_expire(self):
        self.start_host()
        self.start_service()
        with self.connect() as peer:
            peer.sendall(self.key[:1])
            self.assert_closed(peer.recv)
        with self.admit() as peer:
            peer.sendall(request('initialize', 1, **INIT))
            with peer.makefile('rb') as reader:
                self.assertEqual(json.loads(reader.readline())['id'], 1)
                self.assert_closed(reader.read)
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            peer.sendall(request('ping', 2))
            self.assertEqual(json.loads(reader.readline())['id'], 2)
            peer.sendall(b'{')
            self.local(b':mcp status\n')
            self.output(b'mcp: on\n')
            self.assert_closed(reader.read)

    def test_stop_closes_peer_without_unlinking_replacement(self):
        self.start_host()
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            self.endpoint.unlink()
            self.endpoint.symlink_to('server.token')
            self.local(b':mcp stop\n:mcp status\n')
            self.output(b'mcp: off\n')
            self.assert_closed(peer.recv)
        self.assertTrue(self.endpoint.is_symlink())
        self.assertEqual(os.readlink(self.endpoint), 'server.token')

    def test_pty_retains_partial_line_without_extra_prompt(self):
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        try:
            tty.setraw(slave)
            self.start_host(stdin=slave)
        finally:
            os.close(slave)
        errors = self.child.stderr
        assert errors is not None

        def prompt():
            self.assertTrue(select.select([errors], [], [], 5)[0])
            self.assertEqual(errors.read(6), b'main> ')

        self.output(b'Available packages:\n')
        prompt()
        os.write(master, b':mcp start .\n')
        self.diagnostic(b'aishell: MCP service started\n')
        prompt()
        os.write(master, b':mcp sta')
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            peer.sendall(request('ping', 2))
            self.assertEqual(json.loads(reader.readline())['id'], 2)
            self.diagnostic(b'aishell: MCP peer admitted\n')
            self.diagnostic(b'aishell: MCP session ready\n')
            self.assertFalse(select.select([errors], [], [], 0.05)[0])
            os.write(master, b'tus\n')
            self.output(b'mcp: on\n')
            prompt()
        os.write(master, b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())

    def test_foreground_stdin_keeps_bytes_after_command_newline(self):
        self.host.extend(['--external', 'copy=/usr/bin/cat'])
        self.start_host()
        self.start_service()
        content = b'one\x00two\n:mcp stop\n\xff'
        self.local(b'copy\n' + content)
        assert self.child.stdin is not None
        self.child.stdin.close()
        self.child.stdin = None
        out, errors = self.child.communicate(timeout=5)
        self.assertEqual((self.child.returncode, out), (0, content))
        self.assertEqual(errors.splitlines(), [b'aishell: MCP service started',
                                               b'aishell: MCP service stopped'])
        self.assertFalse(self.endpoint.exists())

    def test_unread_replies_do_not_block_local_commands(self):
        self.start_host()
        self.start_service()
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            # Each reply is about 3.5 KiB. This exceeds Linux's socket queue.
            frame = request('ping', 'x' * 3500)
            sent = 0
            peer.setblocking(False)
            limit = time.monotonic() + 1
            while sent < len(frame) * 512:
                try:
                    sent += peer.send(frame[sent % len(frame):])
                except BlockingIOError:
                    remaining = limit - time.monotonic()
                    if remaining <= 0 or not select.select(
                            [], [peer], [], remaining)[1]:
                        break
            self.assertGreaterEqual(sent, 2 * len(frame))
            self.assertLess(sent, len(frame) * 512, 'test did not stall output')
            self.local(b':mcp status\n')
            self.output(b'mcp: on\n')
            # Do not drain the stalled socket. Observe admission of a fresh
            # peer instead, proving release without output making progress.
            deadline = time.monotonic() + 5
            while True:
                with self.connect() as another:
                    try:
                        another.sendall(self.key)
                        if another.recv(1) == b'\x01':
                            break
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                self.assertLess(time.monotonic(), deadline,
                                'stalled peer did not expire')
                time.sleep(0.05)

    def test_relay_preserves_standard_stdio_and_rejects_bad_credentials(self):
        self.start_host()
        self.start_service()
        relay_key = self.run_dir / 'relay.token'
        init = request('initialize', 1, **INIT)

        def run(*args):
            return subprocess.run([*RELAY, *args], input=init,
                                  capture_output=True, cwd=self.run_dir,
                                  env=self.env, timeout=5)

        def rejected(*args):
            result = run(*args)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertEqual(result.stdout, b'')

        rejected()
        relay_key.symlink_to('server.token')
        rejected()
        relay_key.unlink()
        relay_key.write_bytes(bytes(byte ^ 255 for byte in self.key))
        relay_key.chmod(0o600)
        rejected()
        relay_key.write_bytes(self.key)
        relay_key.chmod(0o640)
        rejected()
        relay_key.chmod(0o600)
        self.run_dir.chmod(0o750)
        try:
            rejected()
        finally:
            self.run_dir.chmod(0o700)
        rejected('/bin/true')
        result = run()
        self.assertEqual((result.returncode, result.stderr), (0, b''), result)
        self.assertEqual(len(result.stdout.splitlines()), 1)
        self.assertEqual(json.loads(result.stdout)['result']['protocolVersion'],
                         '2025-11-25')

    @unittest.skipUnless(os.getenv('AISHELL_TEST_MCP_SDK') == '1',
                         'run test-mcp-sdk with the pinned Python SDK')
    def test_sdk_calls_live_host_via_relay(self):
        self.start_host()
        self.start_service()

        async def check(sdk):
            tools = (await sdk.list_tools()).tools
            self.assertEqual([tool.name for tool in tools], ['pkg_list'])
            self.assertIs(tools[0].input_schema['additionalProperties'], False)
            output = await sdk.call_tool('pkg_list', {})
            self.assertFalse(output.is_error)
            self.assertEqual(output.structured_content, {'rows': []})
            self.assertEqual(json.loads(output.content[0].text),
                             output.structured_content)
            self.local(b':loaded --json\n')
            self.output(b'{"schema_version":1,"packages":[]}\n')
            self.assertFalse((self.run_dir / '.mysh').exists())

        self.sdk_check(check)

    @unittest.skipUnless(os.getenv('AISHELL_TEST_MCP_SDK') == '1',
                         'run test-mcp-sdk with the pinned Python SDK')
    def test_sdk_discovers_and_repeats_list_files_via_relay(self):
        work = self.start_list_files()
        (work / 'sub').mkdir()
        item = work / 'sub/item'
        item.write_bytes(b'1234')
        os.utime(item, (100, 100))
        expected = {'rows': [{'name': 'item', 'type': 'regular',
                              'size': 4, 'mtime': 100}]}

        async def check(sdk):
            tools = (await sdk.list_tools()).tools
            self.assertEqual([tool.name for tool in tools],
                             ['pkg_list', 'list_files'])
            for _ in range(2):
                output = await sdk.call_tool('list_files', {'path': 'sub'})
                self.assertFalse(output.is_error)
                self.assertEqual(output.structured_content, expected)
                self.assertEqual(json.loads(output.content[0].text), expected)
            self.local(b':mcp status\n')
            self.output(b'mcp: on\n')

        self.sdk_check(check)

    @unittest.skipUnless(os.getenv('AISHELL_TEST_MCP_SDK') == '1',
                         'run test-mcp-sdk with the pinned Python SDK')
    def test_sdk_discovers_and_calls_generated_hello(self):
        self.ls_catalog()
        self.start_host()
        self.start_service()

        async def check(sdk):
            self.assertEqual([t.name for t in (await sdk.list_tools()).tools],
                             ['pkg_list'])
            self.local(b':load hello\n:mcp status\n')
            self.output(b'mcp: on\n')
            tools = {t.name: t for t in (await sdk.list_tools()).tools}
            option = tools['hello'].input_schema['properties']['name']
            self.assertEqual(option['type'], 'string')
            self.assertEqual(option['default'], 'world')
            result = await sdk.call_tool('hello', {'name': 'Ada'})
            self.assertFalse(result.is_error)
            self.assertEqual(result.content[0].text, 'Hello, Ada!\n')
            result = await sdk.call_tool('hello', {'name': 7})
            self.assertTrue(result.is_error)

        self.sdk_check(check)

    @unittest.skipUnless(os.getenv('AISHELL_TEST_MCP_SDK') == '1',
                         'run test-mcp-sdk with the pinned Python SDK')
    def test_sdk_discovers_and_calls_default_listener(self):
        self.auto_host()
        run_dir = self.auto_endpoint()

        async def check(sdk):
            tools = (await sdk.list_tools()).tools
            self.assertEqual([tool.name for tool in tools], ['pkg_list'])
            result = await sdk.call_tool('pkg_list', {})
            self.assertFalse(result.is_error)
            self.assertEqual(result.structured_content, {'rows': []})

        self.sdk_check(check, run_dir)
        self.assertFalse(run_dir.exists())

    @unittest.skipUnless(os.getenv('AISHELL_TEST_MCP_SDK') == '1',
                         'run test-mcp-sdk with the pinned Python SDK')
    def test_sdk_admin_exact_selection_via_native_relay(self):
        _, version, release = self.install_catalog_hello()
        payload = release / 'lib/hello.so'
        original = payload.read_bytes()
        selection = release.parent / '.active/hello'
        self.start_host()
        self.local(b':mcp start-admin .\n:mcp status\n')
        self.output(b'mcp: on (package admin)\n')

        async def check(sdk):
            async def discover():
                return {t.name: t for t in (await sdk.list_tools()).tools}

            identity = {'name': 'hello', 'version': version}
            tools = await discover()
            self.assertEqual(set(tools),
                             {'pkg_list', 'pkg_activate', 'pkg_deactivate'})
            for name in ('pkg_activate', 'pkg_deactivate'):
                schema = tools[name].input_schema
                self.assertEqual(set(schema['required']), set(identity))
                self.assertFalse(schema['additionalProperties'])
                self.assertEqual({k: v['type']
                                  for k, v in schema['properties'].items()},
                                 dict.fromkeys(identity, 'string'))
            result = await sdk.call_tool('pkg_activate', identity)
            self.assertFalse(result.is_error)
            self.assertEqual(result.structured_content['status'], 'ok')
            self.assertTrue(result.structured_content['committed'])
            self.assertEqual(selection.read_text().strip(), version)
            self.assertIn('hello', await discover())
            greeting = await sdk.call_tool('hello', {'name': 'Ada'})
            self.assertEqual(greeting.content[0].text, 'Hello, Ada!\n')
            self.local(b'hello --name Ada\n')
            self.output(b'Hello, Ada!\n')
            for tool, status in (('pkg_activate', 'not_found'),
                                 ('pkg_deactivate', 'version_mismatch')):
                result = await sdk.call_tool(tool, dict(identity,
                                                        version='0.0.0'))
                self.assertTrue(result.is_error)
                self.assertEqual(result.structured_content['status'], status)
                self.assertFalse(result.structured_content['committed'])
                self.assertEqual(selection.read_text().strip(), version)
                self.assertIn('hello', await discover())
                greeting = await sdk.call_tool('hello', {'name': 'Ada'})
                self.assertEqual(greeting.content[0].text, 'Hello, Ada!\n')
            result = await sdk.call_tool('pkg_deactivate', identity)
            self.assertFalse(result.is_error)
            self.assertTrue(result.structured_content['committed'])
            self.assertNotIn('hello', await discover())
            with self.assertRaises(MCPError) as error:
                await sdk.call_tool('hello', {})
            self.assertEqual(error.exception.error.code, -32602)
            self.assertFalse(selection.exists())
            self.assertEqual(payload.read_bytes(), original)

        from mcp.shared.exceptions import MCPError
        self.sdk_check(check, relay=[str(ROOT / 'build/mcp-relay')])

    @unittest.skipUnless(os.getenv('AISHELL_TEST_MCP_SDK') == '1',
                         'requires the pinned MCP SDK')
    def test_sdk_upload_install_activate_and_call_via_native_relay(self):
        version, files = self.upload_bundle()
        catalog = self.run_local('--available-json')
        self.assertEqual(catalog.returncode, 0, catalog.stderr)
        self.assertEqual(json.loads(catalog.stdout)['packages'], [])
        self.approve_upload(files)
        self.start_upload_admin()
        store = self.run_dir / '.mysh/pkgs'

        async def check(sdk):
            async def call(tool, args, status='ok'):
                reply = await sdk.call_tool(tool, args)
                self.assertEqual(reply.is_error, status != 'ok')
                self.assertEqual(reply.structured_content['status'], status)
                return reply.structured_content

            async def names():
                return {tool.name for tool in (await sdk.list_tools()).tools}

            async def upload():
                args = {'files': self.upload_inventory(files)}
                ident = (await call('pkg_upload_begin', args))['upload_id']
                for chunk in self.upload_chunks(files, ident):
                    await call('pkg_upload_chunk', chunk)
                args = {'upload_id': ident}
                await call('pkg_upload_finish', args)
                return args

            self.assertNotIn('hello', await names())
            self.assertIn('pkg_install', await names())
            args = await upload()
            self.assertFalse(store.exists())
            self.assertTrue((await call('pkg_install', args))['committed'])
            self.assertFalse((store / '.active').exists())
            self.assertNotIn('hello', await names())
            await call('pkg_install', args, 'unknown_upload')
            payload = store / f'hello-{version}' / 'lib/hello.so'
            installed = payload.stat()
            duplicate = await call('pkg_install', await upload(), 'rejected')
            self.assertFalse(duplicate['committed'])
            self.assertEqual(payload.stat(), installed)
            self.assertEqual(payload.read_bytes(), files['lib/hello.so'])
            await call('pkg_activate', {'name': 'hello', 'version': version})
            self.assertIn('hello', await names())
            greeting = await sdk.call_tool('hello', {'name': 'Ada'})
            self.assertEqual(greeting.content[0].text, 'Hello, Ada!\n')
            self.local(b'hello --name Ada\n')
            self.output(greeting.content[0].text.encode())

        self.sdk_check(check, relay=[str(ROOT / 'build/mcp-relay')])

    def sdk_check(self, check, automatic_dir=None, relay=RELAY):
        import anyio
        from mcp import ClientSession
        from mcp.client.stdio import StdioServerParameters, stdio_client

        self.assertEqual(importlib.metadata.version('mcp'), '2.0.0')
        run_dir = automatic_dir or self.run_dir
        if automatic_dir is None:
            relay_key = run_dir / 'relay.token'
            relay_key.write_bytes(self.key)
            relay_key.chmod(0o600)

        async def call():
            params = StdioServerParameters(command=relay[0], args=relay[1:],
                                           cwd=run_dir, env=self.env)
            with anyio.fail_after(10):
                async with stdio_client(params) as (reader, writer):
                    async with ClientSession(
                            reader, writer,
                            read_timeout_seconds=4) as sdk:
                        result = await sdk.initialize()
                        self.assertEqual(result.protocol_version, '2025-11-25')
                        await check(sdk)

        anyio.run(call)
        self.local(b':quit\n')
        self.assertEqual(self.child.wait(timeout=5), 0)
        self.assertFalse(self.endpoint.exists())
