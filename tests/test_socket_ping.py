"""Exercise socket-ping with a private Unix socket and the native host."""
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import unittest
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parents[1]


class SocketPing(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='p-')
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / 'peer'
        self.env = {'HOME': tmp.name, 'LC_ALL': 'C', 'PATH': '/nonexistent'}
        self.catalog = Path(os.environ['AISHELL_TEST_CATALOG']).resolve(strict=True)
        self.host = [ROOT / 'build/aishell', '--no-mcp', '--catalog', self.catalog]
        self.route = [*self.host, '--load', 'socket-ping', 'socket-ping']

    def invoke(self, argv, script=b''):
        return subprocess.run(argv, input=script, capture_output=True,
                              env=self.env, cwd=self.path.parent, timeout=5)

    def test_registry_and_help_require_explicit_load(self):
        catalog = json.loads(self.catalog.read_bytes())
        package = next((p for p in catalog['packages']
                        if p['name'] == 'socket-ping'), None)
        self.assertIsNotNone(package, 'socket-ping is missing from the catalog')
        metadata = json.loads((self.catalog.parent / package['path'] /
                               'metadata/commands.json').read_bytes())
        help_text = metadata['commands'][0]['usage'].encode() + b'\n'
        self.assertIn(b'Usage: socket-ping SOCKET', help_text)
        result = self.invoke([*self.host, 'socket-ping', '-h'])
        self.assertEqual(result.returncode, 127, result.stderr)
        result = self.invoke([*self.route, '-h'])
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, help_text, b''))
        result = self.invoke([*self.host, '--load', 'socket-ping', '--load',
                              'help'], b'help socket-ping\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(help_text, result.stdout)


    def exchange(self, serve, script=None, route=None):
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(str(self.path))
            listener.listen(1)
            listener.settimeout(2)

            def peer():
                with listener.accept()[0] as connection:
                    connection.settimeout(2)
                    with connection.makefile('rb') as request:
                        self.assertEqual(request.readline(6), b'PING\n')
                    serve(connection)

            with ThreadPoolExecutor(max_workers=1) as worker:
                future = worker.submit(peer)
                start = time.monotonic()
                result = (self.invoke([*(route or self.route), self.path])
                          if script is None
                          else self.invoke(self.host, script))
                elapsed = time.monotonic() - start
                future.result()
        return result, elapsed

    def test_split_reply_is_printed_through_the_shell_loop(self):
        def serve(peer):
            peer.sendall(b'OK serv')
            time.sleep(0.04)
            peer.sendall(b'ice ready\n')
            self.assertEqual(peer.recv(1), b'')  # Client does not wait for EOF.

        script = f':load socket-ping\nsocket-ping "{self.path}"\n'.encode()
        result, _ = self.exchange(serve, script)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, b'service ready\n', b''))

    def test_short_and_interrupted_io_resumes_the_same_request(self):
        result, _ = self.exchange(lambda peer: peer.sendall(b'OK ready\n'),
                                  route=[ROOT / 'build/test_socket_ping_io'])
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, b'ready\n', b''))

    def test_refusal_is_reported(self):
        with socket.socket(socket.AF_UNIX) as stale:
            stale.bind(str(self.path))
        result = self.invoke([*self.route, self.path])
        self.assert_failure(result, b'connect: Connection refused')

    def assert_failure(self, result, diagnostic):
        self.assertEqual((result.returncode, result.stdout), (1, b''),
                         result.stderr)
        self.assertIn(diagnostic, result.stderr)

    def test_incomplete_reply_is_not_printed(self):
        result, _ = self.exchange(lambda peer: peer.sendall(b'OK partial'))
        self.assert_failure(result, b'incomplete reply')

    def test_malformed_reply_is_not_printed(self):
        result, _ = self.exchange(lambda peer: peer.sendall(b'OK bad\x1b[0m\n'))
        self.assert_failure(result, b'malformed reply')

    def test_maximum_reply_is_accepted(self):
        text = b'x' * 256
        result, _ = self.exchange(lambda peer: peer.sendall(b'OK ' + text + b'\n'))
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, text + b'\n', b''))

    def test_oversized_reply_is_not_printed(self):
        result, _ = self.exchange(lambda peer: peer.sendall(b'OK ' + b'x' * 257))
        self.assert_failure(result, b'reply exceeds 256 bytes')

    def test_reply_progress_does_not_reset_the_deadline(self):
        def serve(peer):
            peer.sendall(b'OK ')
            for _ in range(9):
                time.sleep(0.2)
                try:
                    peer.sendall(b'x')
                except BrokenPipeError:
                    return
            peer.sendall(b'\n')

        result, elapsed = self.exchange(serve)
        self.assert_failure(result, b'exchange timed out')
        self.assertGreaterEqual(elapsed, 0.9)
        self.assertLess(elapsed, 1.7)

    def test_rejects_invalid_path_and_extra_operands(self):
        for args in ([], ['peer'], ['/' + 'x' * 107], [self.path, 'extra']):
            with self.subTest(args=args):
                result = self.invoke([*self.route, *args])
                self.assertEqual((result.returncode, result.stdout), (2, b''))
                self.assertIn(b'absolute Unix socket path', result.stderr)

if __name__ == '__main__':
    unittest.main()
