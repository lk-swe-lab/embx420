"""Test the native relay with private laptop sockets and a live AiShell."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import tempfile
import unittest

INIT = {'protocolVersion': '2025-11-25', 'capabilities': {},
        'clientInfo': {'name': 'transport-test', 'version': '1'}}


def request(method, ident=None, **params):
    value = {'jsonrpc': '2.0', 'method': method, 'params': params}
    if ident is not None:
        value['id'] = ident
    return json.dumps(value, ensure_ascii=False).encode() + b'\n'


ROOT = Path(__file__).resolve().parents[1]
RELAY = Path(os.environ.get('AISHELL_TEST_RELAY',
                            ROOT / 'build/mcp-relay')).resolve()
HOST = Path(os.environ.get('AISHELL_TEST_PROGRAM',
                           ROOT / 'build/aishell')).resolve()
TOKEN = bytes(range(32))
CLOSED = b'aishell MCP relay closed\n'


class Relay(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='cr-')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.env = {'HOME': str(self.root), 'TMPDIR': str(self.root),
                    'PATH': '/nonexistent', 'LC_ALL': 'C'}
        if 'ASAN_OPTIONS' in os.environ:
            self.env['ASAN_OPTIONS'] = os.environ['ASAN_OPTIONS']

    def launch(self, args, cwd):
        child = subprocess.Popen(args, stdin=subprocess.PIPE, bufsize=0,
                                 stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE,
                                 cwd=cwd, env=self.env)
        self.addCleanup(self.reap, child)
        return child

    @staticmethod
    def reap(child):
        if child.poll() is None:
            child.kill()
        child.communicate(timeout=5)

    def line(self, child):
        self.assertTrue(select.select([child.stdout], [], [], 5)[0],
                        'timed out waiting for stdout')
        # Read each byte with a deadline, including partial-line failures.
        # Buffered read-ahead would hide bytes from select on the next call.
        line = bytearray()
        while True:
            byte = child.stdout.read(1)
            self.assertTrue(byte, 'stdout ended before a full line')
            line += byte
            if byte == b'\n':
                return bytes(line)
            self.assertTrue(select.select([child.stdout], [], [], 5)[0],
                            'timed out inside an output line')

    def test_live_discovery_and_hello(self):
        catalog = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
        host = self.launch([HOST, '--catalog', catalog, '--load', 'hello'],
                           self.root)
        host.stdin.write(b'mcp status\nmcp endpoint\n')
        self.assertEqual(self.line(host), b'mcp: on\n')
        run = Path(os.fsdecode(self.line(host).rstrip(b'\n')))
        self.assertEqual(run.parent, self.root)
        relay = self.launch([RELAY], run)

        relay.stdin.write(request('initialize', 1, **INIT))
        reply = json.loads(self.line(relay))
        self.assertEqual(reply['result']['protocolVersion'], '2025-11-25')
        relay.stdin.write(request('notifications/initialized') +
                          request('tools/list', 2))
        reply = json.loads(self.line(relay))
        self.assertEqual(reply['id'], 2)
        self.assertEqual({t['name'] for t in reply['result']['tools']},
                         {'pkg_list', 'hello'})
        relay.stdin.write(request('tools/call', 3, name='hello',
                                  arguments={'name': 'Ada'}))
        reply = json.loads(self.line(relay))
        self.assertEqual(reply['id'], 3)
        self.assertEqual(reply['result']['content'][0]['text'],
                         'Hello, Ada!\n')
        relay.stdin.close()
        relay.stdin = None
        self.assertEqual(relay.communicate(timeout=5), (b'', b''))
        self.assertEqual(relay.returncode, 0)
        host.stdin.write(b'mcp status\nexit\n')
        out, errors = host.communicate(timeout=5)
        self.assertEqual(out, b'mcp: on\n')
        self.assertEqual(errors.splitlines(), [
            b'aishell: MCP service started',
            b'aishell: MCP peer admitted',
            b'aishell: MCP session ready',
            b'aishell: MCP peer closed (EOF)',
            b'aishell: MCP service stopped',
        ])
        self.assertEqual(host.returncode, 0)
        self.assertFalse(run.exists())

    def endpoint(self):
        server = socket.socket(socket.AF_UNIX)
        self.addCleanup(server.close)
        path = self.root / 'mcp.sock'
        server.bind(str(path))
        path.chmod(0o600)
        server.listen()
        server.settimeout(5)
        key = self.root / 'relay.token'
        key.touch(mode=0o600)
        key.write_bytes(TOKEN)
        return server, path, key

    def accept(self, server):
        peer, _ = server.accept()
        self.addCleanup(peer.close)
        peer.settimeout(5)
        with peer.makefile('rb', buffering=0) as stream:
            received = bytearray()
            while len(received) < len(TOKEN):
                part = stream.read(len(TOKEN) - len(received))
                self.assertTrue(part, 'relay closed before sending the token')
                received.extend(part)
        self.assertEqual(received, TOKEN)
        return peer

    def rejected(self, relay):
        self.assertEqual(relay.communicate(b'not admitted', timeout=6),
                         (b'', CLOSED))
        self.assertEqual(relay.returncode, 1)

    def test_reject_unsafe_endpoint_before_connect(self):
        server, path, key = self.endpoint()
        target = self.root / 'target'
        for case in ('directory mode', 'socket mode', 'socket link',
                     'token mode', 'token link', 'short token', 'long token'):
            with self.subTest(case=case):
                if case == 'directory mode':
                    self.root.chmod(0o750)
                elif case == 'socket mode':
                    path.chmod(0o660)
                elif case == 'socket link':
                    path.rename(target)
                    path.symlink_to(target.name)
                elif case == 'token mode':
                    key.chmod(0o640)
                elif case == 'token link':
                    key.rename(target)
                    key.symlink_to(target.name)
                else:
                    key.write_bytes(TOKEN[:-1] if case == 'short token'
                                    else TOKEN + b'!')
                try:
                    self.rejected(self.launch([RELAY], self.root))
                    self.assertFalse(select.select([server], [], [], 0)[0],
                                     'relay connected to an unsafe endpoint')
                finally:
                    for entry, mode in ((path, 0o600), (key, 0o600)):
                        if entry.is_symlink():
                            entry.unlink()
                            target.rename(entry)
                        entry.chmod(mode)
                    key.write_bytes(TOKEN)
                    self.root.chmod(0o700)

    def test_bad_ack_does_not_forward_input(self):
        server, _, _ = self.endpoint()
        relay = self.launch([RELAY], self.root)
        peer = self.accept(server)
        peer.sendall(b'\x00')
        self.rejected(relay)
        self.assertEqual(peer.recv(1), b'')

    def test_missing_ack_times_out_without_forwarding_input(self):
        server, _, _ = self.endpoint()
        relay = self.launch([RELAY], self.root)
        peer = self.accept(server)
        self.rejected(relay)
        self.assertEqual(peer.recv(1), b'')

    def test_binary_round_trip_and_final_output_after_stdin_eof(self):
        server, _, _ = self.endpoint()
        relay = self.launch([RELAY], self.root)
        peer = self.accept(server)
        data = bytes(range(256)) * 4096
        final = b'\x00after EOF\xff'

        def exchange():
            received = bytearray()
            peer.sendall(b'\x01')
            while (part := peer.recv(3079)):
                received.extend(part)
                peer.sendall(part)
            peer.sendall(final)
            peer.shutdown(socket.SHUT_WR)
            return received

        with ThreadPoolExecutor(max_workers=1) as pool:
            result = pool.submit(exchange)
            self.assertEqual(relay.communicate(data, timeout=10),
                             (data + final, b''))
            self.assertEqual(result.result(), data)
        self.assertEqual(relay.returncode, 0)

    def test_peer_close_drains_stdout_without_waiting_for_stdin(self):
        server, _, _ = self.endpoint()
        relay = self.launch([RELAY], self.root)
        peer = self.accept(server)
        peer.sendall(b'\x01final line\n')
        peer.close()
        self.assertEqual(self.line(relay), b'final line\n')
        self.assertEqual(relay.wait(timeout=5), 0)
        self.assertEqual(relay.communicate(timeout=5), (b'', b''))


if __name__ == '__main__':
    unittest.main()
