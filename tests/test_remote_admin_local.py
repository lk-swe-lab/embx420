"""Summary: Exercise the real native host through private local MCP.

Purpose: Keep Pico admin acceptance separate from ARM and deployment claims.
Only test-created HOME and run directories can receive writes.
"""
import contextlib
import hashlib
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell'))
CATALOG = Path(os.environ.get('AISHELL_TEST_CATALOG',
                              ROOT / 'build/catalog-0.4.27/catalog.json'))
VERSION = json.loads(CATALOG.read_text())['packages'][0]['version']
BUNDLE = CATALOG.parent / ('hello-' + VERSION)
ADMIN = {'pkg_activate', 'pkg_deactivate', 'pkg_upload_begin',
         'pkg_upload_chunk', 'pkg_upload_finish', 'pkg_upload_abort',
         'pkg_install', 'pkg_uninstall'}


def inventory(path):
    """Record payload bytes and modes, excluding traversal-induced atime."""
    return {str(p.relative_to(path)): (
        hashlib.sha256(p.read_bytes()).hexdigest(),
        p.stat().st_mode & 0o7777)
        for p in path.rglob('*') if p.is_file()}


def approved_files():
    """Use the delivered real hello package, not a synthetic command."""
    manifest = json.loads((BUNDLE / 'pkg.json').read_bytes())
    names = sorted(['pkg.json', *manifest['files']])
    return [(name, (BUNDLE / name).read_bytes()) for name in names]


def approval(files):
    """Match the inspected header-plus-bytes upload digest format."""
    digest = hashlib.sha256()
    for name, data in files:
        digest.update(f'{name}\n{len(data)}\n'.encode('ascii'))
        digest.update(data)
    return digest.hexdigest()


class Peer:
    def __init__(self, host, run):
        self.host = host
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(5)
        fd = os.open(run, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            self.sock.connect(f'/proc/self/fd/{fd}/mcp.sock')
        finally:
            os.close(fd)
        self.sock.sendall((run / 'server.token').read_bytes())
        if self.sock.recv(1) != b'\x01':
            raise AssertionError('private MCP admission refused')
        self.stream = self.sock.makefile('rb')
        self.sequence = 0
        response = self.rpc('initialize', {'protocolVersion': '2025-11-25',
                            'capabilities': {}, 'clientInfo': {
                                'name': 'offline-admin-test', 'version': '1'}})
        assert response['result']['protocolVersion'] == '2025-11-25', response
        self.send({'jsonrpc': '2.0', 'method': 'notifications/initialized'})

    def send(self, payload):
        self.sock.sendall(json.dumps(payload, separators=(',', ':')).encode()
                          + b'\n')

    def rpc(self, method, params):
        self.sequence += 1
        self.send({'jsonrpc': '2.0', 'id': self.sequence,
                   'method': method, 'params': params})
        raw = self.stream.readline(65537)
        assert raw.endswith(b'\n') and len(raw) <= 65536, raw
        reply = json.loads(raw)
        assert reply['id'] == self.sequence, reply
        return reply

    def call(self, name, arguments):
        return self.rpc('tools/call', {'name': name, 'arguments': arguments})

    def names(self):
        return {tool['name'] for tool in
                self.rpc('tools/list', {})['result']['tools']}

    def close(self):
        self.stream.close()
        self.sock.close()


class RemoteAdminLocal(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='ra-')
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.home = self.base / 'h'
        self.home.mkdir(mode=0o700)
        self.files = approved_files()
        self.source_before = inventory(BUNDLE)
        self.env = {'HOME': str(self.home), 'PATH': '/nonexistent',
                    'LC_ALL': 'C', 'TMPDIR': str(self.base)}
        for key in ('ASAN_OPTIONS', 'UBSAN_OPTIONS'):
            if key in os.environ:
                self.env[key] = os.environ[key]

    def tearDown(self):
        self.assertEqual(inventory(BUNDLE), self.source_before)

    @contextlib.contextmanager
    def host(self, admin=True, digest=True):
        run = self.base / ('r' + str(time.monotonic_ns()))
        run.mkdir(mode=0o700)
        token = run / 'server.token'
        token.write_bytes(os.urandom(32))
        token.chmod(0o600)
        if digest:
            policy = run / 'upload.sha256'
            policy.write_text(approval(self.files) + '\n')
            policy.chmod(0o600)
        command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG)]
        process = subprocess.Popen(command, cwd=self.base, env=self.env,
                                   stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE)
        peer = None
        try:
            start = 'start-admin' if admin else 'start'
            process.stdin.write(f'mcp {start} {run}\n'.encode())
            process.stdin.flush()
            deadline = time.monotonic() + 5
            while not (run / 'mcp.sock').exists():
                if process.poll() is not None or time.monotonic() > deadline:
                    raise AssertionError('host did not start private MCP')
                select.select([], [], [], 0.005)
            peer = Peer(process, run)
            yield peer, run
        finally:
            if peer:
                peer.close()
            if process.poll() is None:
                process.stdin.close()
                process.stdin = None
            try:
                out, err = process.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                out, err = process.communicate()
                self.fail(f'host cleanup timed out: {out!r} {err!r}')
            self.assertEqual(process.returncode, 0, (out, err))
            self.assertNotIn(b'ERROR: AddressSanitizer', err)
            self.assertNotIn(b'runtime error:', err)
            self.assertFalse((run / 'mcp.sock').exists())
            self.assertFalse((run / '.mcp-upload').exists())

    def status(self, reply):
        self.assertNotIn('error', reply, reply)
        return reply['result']['structuredContent']

    def upload(self, peer):
        begin = self.status(peer.call('pkg_upload_begin', {'files': [
            {'path': name, 'size': len(data)} for name, data in self.files]}))
        self.assertEqual(begin['status'], 'ok', begin)
        upload_id = begin['upload_id']
        for file_id, (_, data) in enumerate(self.files):
            for offset in range(0, len(data), 1024):
                chunk = self.status(peer.call('pkg_upload_chunk', {
                    'upload_id': upload_id, 'file_id': file_id,
                    'offset': offset,
                    'data': data[offset:offset + 1024].hex()}))
                self.assertEqual(chunk['status'], 'ok', chunk)
        return upload_id

    def install(self, peer):
        upload_id = self.upload(peer)
        finish = self.status(peer.call('pkg_upload_finish',
                                       {'upload_id': upload_id}))
        self.assertEqual(finish['status'], 'ok', finish)
        result = self.status(
            peer.call('pkg_install', {'upload_id': upload_id}))
        self.assertEqual(result, {'status': 'ok', 'committed': True,
                                  'name': 'hello', 'version': VERSION})
        return self.home / '.mysh/pkgs' / f'hello-{VERSION}'

    def test_readonly_listener_hides_and_refuses_guessed_admin_names(self):
        with self.host(admin=False) as (peer, _):
            self.assertFalse(peer.names() & ADMIN)
            for name in sorted(ADMIN):
                reply = peer.call(name, {'name': 'hello', 'version': VERSION})
                self.assertIn('error', reply, (name, reply))
            self.assertFalse((self.home / '.mysh').exists())

    def test_admin_without_digest_cannot_install(self):
        with self.host(digest=False) as (peer, _):
            self.assertIn('pkg_activate', peer.names())
            self.assertNotIn('pkg_install', peer.names())
            self.assertIn(
                'error', peer.call('pkg_install', {'upload_id': '0' * 32}))
            self.assertFalse((self.home / '.mysh').exists())

    def test_digest_mismatch_preserves_source_and_never_installs(self):
        with self.host() as (peer, run):
            original = self.files
            self.files = [(name, data + b'X' if name == 'pkg.json' else data)
                          for name, data in original]
            upload_id = self.upload(peer)
            finish = self.status(peer.call('pkg_upload_finish',
                                           {'upload_id': upload_id}))
            self.assertEqual(finish['status'], 'digest_mismatch')
            self.assertFalse(finish['committed'])
            self.assertFalse((run / '.mcp-upload').exists())
            self.assertFalse((self.home / '.mysh').exists())

    def test_exact_local_remover_refuses_unowned_copy(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
        # Remove evidence only on this test-created installed copy.
        os.removexattr(installed, 'user.aishell.owned-v3')
        before = inventory(installed)
        result = subprocess.run(
            [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
             '--load', 'pkg'], input=f'pkg remove hello {VERSION}\n'.encode(),
            cwd=self.base, env=self.env, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 1, result)
        self.assertIn(b'not owned', result.stderr)
        self.assertEqual(inventory(installed), before)
        self.assertFalse(list(installed.parent.glob('.removed-*')))

    def test_real_upload_activate_call_deactivate_and_restart(self):
        with self.host() as (peer, _):
            installed = self.install(peer)
            self.assertTrue(installed.is_dir())
            self.assertEqual(
                inventory(installed).keys(), self.source_before.keys())
            self.assertNotIn('hello', peer.names())
            self.assertFalse((self.home / '.mysh/pkgs/.active/hello').exists())
            args = {'name': 'hello', 'version': VERSION}
            selected = self.status(peer.call('pkg_activate', args))
            self.assertEqual(selected['status'], 'ok')
            self.assertTrue(selected['committed'])
            self.assertIn('hello', peer.names())
            greeting = peer.call('hello', {'name': 'Pico offline'})
            self.assertFalse(
                greeting['result'].get('isError', False), greeting)
            self.assertIn('Pico offline', json.dumps(greeting))
            deactivated = self.status(peer.call('pkg_deactivate', args))
            self.assertEqual(deactivated['status'], 'ok')
            self.assertNotIn('hello', peer.names())
            self.assertTrue(installed.is_dir())
        with self.host() as (peer, _):
            self.assertTrue(installed.is_dir())
            self.assertNotIn('hello', peer.names())
            self.assertIn('error', peer.call('hello', {'name': 'not routed'}))


if __name__ == '__main__':
    unittest.main()
