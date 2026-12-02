"""Test the real AiShell loop with a disposable laptop endpoint."""
import importlib.metadata
import json
import os
import pty
import resource
from pathlib import Path
import select
import socket
import stat
import subprocess
import tempfile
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
        self.host = [PROGRAM]

    def start_host(self, stdin=subprocess.PIPE):
        self.child = subprocess.Popen(self.host, stdin=stdin, bufsize=0,
                                      stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE,
                                      cwd=self.run_dir, env=self.env)
        self.addCleanup(self.reap)

    def reap(self):
        if self.child.poll() is None:
            self.child.kill()
        self.child.communicate(timeout=5)
        for stream in (self.child.stdin, self.child.stdout, self.child.stderr):
            if stream is not None:
                stream.close()

    def output(self, expected):
        stream = self.child.stdout
        assert stream is not None
        self.assertTrue(select.select([stream], [], [], 5)[0],
                        f'no shell output: expected {expected!r}')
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

    def test_local_status_defaults_to_off(self):
        result = self.run_local(data=b':mcp status\n:loaded --json\n:quit\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(result.stdout.startswith(b'mcp: off\n'), result)
        self.assertFalse(self.endpoint.exists())
        for args, data in (((':mcp', 'status'), b''),
                           ((), b':mcp status | :loaded\n')):
            result = self.run_local(*args, data=data)
            self.assertEqual(result.returncode, 2, result)
            self.assertEqual(result.stdout, b'')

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
        self.host = [Path(os.environ['AISHELL_FAULT_PROGRAM']).resolve()]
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
        self.host = [Path(os.environ['AISHELL_FAULT_PROGRAM']).resolve()]
        self.env['AISHELL_FAULT'] = 'mcp-listen'
        result = self.run_local(data=b':mcp start .\n')
        self.assertEqual(result.returncode, 1, result)
        self.assertFalse(self.endpoint.exists())
        self.assertEqual(self.token.read_bytes(), self.key)

    @unittest.skipUnless(os.getenv('AISHELL_FAULT_PROGRAM'),
                         'requires the test-linked fault host')
    def test_failed_bound_socket_stat_preserves_unverified_leaf(self):
        self.host = [Path(os.environ['AISHELL_FAULT_PROGRAM']).resolve()]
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
        prompt()
        os.write(master, b':mcp sta')
        with self.admit() as peer, peer.makefile('rb') as reader:
            self.ready(peer, reader)
            peer.sendall(request('ping', 2))
            self.assertEqual(json.loads(reader.readline())['id'], 2)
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
        self.assertEqual((self.child.returncode, out, errors),
                         (0, content, b''))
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

    def sdk_check(self, check):
        import anyio
        from mcp import ClientSession
        from mcp.client.stdio import StdioServerParameters, stdio_client

        self.assertEqual(importlib.metadata.version('mcp'), '2.0.0')
        relay_key = self.run_dir / 'relay.token'
        relay_key.write_bytes(self.key)
        relay_key.chmod(0o600)

        async def call():
            params = StdioServerParameters(command=RELAY[0], args=RELAY[1:],
                                           cwd=self.run_dir, env=self.env)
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
