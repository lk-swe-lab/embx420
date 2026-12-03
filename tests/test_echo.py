"""Check exact bytes on the two registered echo routes."""
import json
import os
from pathlib import Path
import signal
import stat
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WEEK3 = ROOT / 'build/week3/mysh'
LEGACY = ROOT / 'build/main'
HOST = ROOT / 'build/aishell'


class Echo(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='echo-')
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.env = {'HOME': tmp.name, 'PATH': '/nonexistent', 'LC_ALL': 'C'}
        self.catalog = Path(os.environ['AISHELL_TEST_CATALOG']).resolve(strict=True)
        self.host = [HOST, '--no-mcp', '--catalog', self.catalog]

    def invoke(self, argv, data=b'', stdout=subprocess.PIPE):
        result = subprocess.run(argv, input=data, stdout=stdout,
                                stderr=subprocess.PIPE, timeout=10,
                                cwd=self.home, env=self.env)
        return result.returncode, result.stdout, result.stderr

    def routes(self):
        alias = self.home / 'echo'
        alias.symlink_to(WEEK3)
        return ([WEEK3, 'echo'], [alias], [*self.host, '--load', 'echo', 'echo'])

    def test_known_routes_work(self):
        expected = (0, os.fsencode(self.home) + b'\n', b'')
        self.assertEqual(self.invoke([WEEK3, 'pwd']), expected)
        self.assertEqual(self.invoke([*self.host, '--load', 'pwd'], b'pwd\n'),
                         expected)

    def test_week3_echo_from_manual_input(self):
        self.assertEqual(self.invoke([WEEK3], b'echo one two\necho NEXT\n'),
                         (0, b'one two\nNEXT\n', b''))

    def test_explicit_and_basename_arguments_are_literal(self):
        for route in self.routes():
            with self.subTest(route=route):
                self.assertEqual(self.invoke([*route, 'two words', '', '-n',
                                              b'\xff', r'\n', '-h']),
                                 (0, b'two words  -n \xff \\n -h\n', b''))

    def test_no_operands_prints_one_newline(self):
        for route in self.routes():
            with self.subTest(route=route):
                self.assertEqual(self.invoke(route), (0, b'\n', b''))

    def test_catalog_echo_requires_explicit_load(self):
        status, out, err = self.invoke([*self.host, 'echo', 'not loaded'])
        self.assertEqual((status, out), (127, b''))
        self.assertIn(b'unknown command', err)

    def test_catalog_echo_receives_bnfc_arguments_after_session_load(self):
        script = b":load echo\necho 'two words' '' tail\necho NEXT\n"
        self.assertEqual(self.invoke(self.host, script),
                         (0, b'two words  tail\nNEXT\n', b''))

    def test_catalog_echo_redirect_truncates_in_place_and_keeps_next_stdout(self):
        target = self.home / 'output bytes'
        target.write_bytes(b'previous contents longer than new output\n')
        target.chmod(0o640)
        before = target.stat()
        script = b"echo 'a > b' '' z > 'output bytes'\necho NEXT\n"
        self.assertEqual(self.invoke([*self.host, '--load', 'echo'], script),
                         (0, b'NEXT\n', b''))
        self.assertEqual(target.read_bytes(), b'a > b  z\n')
        after = target.stat()
        self.assertEqual((after.st_dev, after.st_ino),
                         (before.st_dev, before.st_ino))
        self.assertEqual(stat.S_IMODE(after.st_mode), 0o640)

    def test_catalog_echo_redirect_creates_target(self):
        script = b'echo created > new\n'
        self.assertEqual(self.invoke([*self.host, '--load', 'echo'], script),
                         (0, b'', b''))
        self.assertEqual((self.home / 'new').read_bytes(), b'created\n')

    def test_help_matches_catalog_usage(self):
        catalog = json.loads(self.catalog.read_bytes())
        entry = next((p for p in catalog['packages'] if p['name'] == 'echo'), None)
        self.assertIsNotNone(entry, 'echo is missing from the catalog')
        metadata = json.loads((self.catalog.parent / entry['path'] /
                               'metadata/commands.json').read_bytes())
        usage = metadata['commands'][0]['usage'].encode() + b'\n'
        self.assertTrue(usage.startswith(b'Usage: echo '), usage)
        self.assertIn(b'-h', usage)
        for route in self.routes():
            with self.subTest(route=route):
                self.assertEqual(self.invoke([*route, '-h']), (0, usage, b''))

    def test_write_failure_is_reported(self):
        for route in self.routes():
            with self.subTest(route=route), open('/dev/full', 'wb') as full:
                status, _, err = self.invoke([*route, 'cannot write'], stdout=full)
                self.assertEqual(status, 1, err)
                self.assertIn(b'echo: cannot write', err)

    def invoke_with_closed_stdout(self, argv, data=b''):
        reader, writer = os.pipe()
        try:
            os.close(reader)
            status, _, err = self.invoke(argv, data, stdout=writer)
            return status, err
        finally:
            os.close(writer)

    def test_closed_stdout_pipe_is_reported(self):
        for route in self.routes():
            for args in ([], ['literal'], ['-h']):
                with self.subTest(route=route, args=args):
                    self.assertEqual(
                        self.invoke_with_closed_stdout([*route, *args]),
                        (1, b'echo: cannot write: Broken pipe\n'))

    def test_week3_loop_continues_after_closed_stdout_pipe(self):
        self.assertEqual(self.invoke_with_closed_stdout(
            [WEEK3], b'echo first\necho -h\ncd .\n'),
            (0, b'echo: cannot write: Broken pipe\n' * 2))

    def test_echo_does_not_change_sigpipe_for_other_commands(self):
        self.assertEqual(self.invoke_with_closed_stdout(
            [WEEK3], b'echo first\npwd\n'),
            (-signal.SIGPIPE, b'echo: cannot write: Broken pipe\n'))

    def test_closed_pipe_preserves_caller_signal_state(self):
        for mode in ('none', 'process', 'thread', 'both'):
            with self.subTest(mode=mode):
                probe = ROOT / 'build/test_echo_sigpipe'
                self.assertEqual(self.invoke([probe, mode]),
                                 (0, b'', b'echo: cannot write: Broken pipe\n'))

    def test_loaded_echo_can_write_to_a_worker_pipeline(self):
        result = self.invoke([*self.host, '--load', 'echo', '--load', 'cat'],
                             b"echo 'a | b' '' z | cat\n")
        self.assertEqual(result, (0, b'a | b  z\n', b''))

    def test_legacy_route_has_no_echo(self):
        self.assertFalse((ROOT / 'build/modules/echo.so').exists())
        status, out, err = self.invoke([LEGACY], b'echo no\n')
        self.assertEqual((status, out), (127, b''))
        self.assertIn(b'unknown command', err)


if __name__ == '__main__':
    unittest.main()
