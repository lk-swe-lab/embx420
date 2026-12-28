"""Check env using explicit benign environments, never host values."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CATALOG = Path(os.environ.get('AISHELL_TEST_CATALOG',
                              ROOT / 'build/catalog-0.4.33/catalog.json'))
VERSION = next(p['version'] for p in json.loads(CATALOG.read_text())['packages']
               if p['name'] == 'env')
PROGRAM = Path(os.environ.get('AISHELL_ENV_TEST_PROGRAM', ROOT / 'build/aishell'))


class EnvTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.home = Path(self.tmp.name)
        self.environment = dict(PATH='/usr/bin:/bin', HOME=str(self.home),
                                LC_ALL='C', ZED='last', ALPHA='a=b')

    def call(self, args, *, load=True, data=None, environment=None):
        command = [str(PROGRAM), '--no-mcp',
                   '--catalog', str(CATALOG)]
        if load:
            command += ['--load', 'env']
        if data is None:
            command += ['env', *args]
        return subprocess.run(command, input=data, cwd=self.home,
                              env=self.environment if environment is None
                              else environment, capture_output=True, timeout=5)

    def test_json(self):
        result = self.call(['--json'])
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), {'env': self.environment})
        self.assertEqual(result.stderr, b'')

    def test_empty_environment(self):
        for args, expected in [([], b''), (['--json'], b'{"env":{}}\n')]:
            result = self.call(args, environment={})
            self.assertEqual((result.returncode, result.stdout, result.stderr),
                             (0, expected, b''))

    def test_help_is_shared_and_does_not_list_values(self):
        expected = self.call(['--help'])
        self.assertEqual(expected.returncode, 0)
        self.assertIn(b'--json', expected.stdout)
        self.assertIn(b'List environment variables', expected.stdout)
        self.assertNotIn(b'a=b', expected.stdout)
        self.assertEqual(self.call(['-h']).stdout, expected.stdout)
        result = self.call([], data=b'pkg load help\nhelp env\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, expected.stdout)
        metadata = json.loads((CATALOG.parent / ('env-' + VERSION) /
                               'metadata/commands.json').read_text())
        self.assertEqual(metadata['commands'][0]['usage'],
                         expected.stdout.decode().rstrip('\n'))

    def test_errors_are_bounded_and_write_no_output(self):
        for args in [['--bogus'], ['-h-'], ['-hh'], ['-?'], ['VALUE=x'],
                     ['/bin/true'], ['--', 'operand'], ['--help', 'operand'],
                     ['--json', '--json'], ['--json=bad'], ['operand', '-h']]:
            with self.subTest(args=args):
                result = self.call(args)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, b'')
                self.assertIn(b'env', result.stderr)

    def test_json_controls_equals_empty_values_and_utf8(self):
        environment = dict(self.environment, EMPTY='', SPACES='two words',
                           CONTROLS='\n\r\t"\\', UNICODE='é', SAME='x=y=z')
        result = self.call(['--json'], environment=environment)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), {'env': environment})
        result = self.call(['--json'], environment={b'BAD': b'\xff'})
        self.assertEqual((result.returncode, result.stdout), (1, b''))
        self.assertTrue(result.stderr)

    def test_repeated_session_and_catalog_boundaries(self):
        unknown = self.call([], load=False)
        self.assertEqual(unknown.returncode, 127)
        data = (b'pkg load env\nenv --json\nenv --bogus\n'
                b'env --json\nenv --help\nenv --json\n')
        result = self.call([], load=False, data=data)
        self.assertEqual(result.returncode, 0, result.stderr)
        marker = self.call(['--json']).stdout
        self.assertEqual(result.stdout.count(marker), 3)
        self.assertEqual(self.call([], load=False).returncode, 127)
        # No worker ABI is claimed. Reject pipeline use before file creation.
        output = self.home / 'must-not-exist'
        result = self.call([], data=b'env | env > ' +
                           str(output).encode() + b'\n')
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(output.exists())
        host_symbols = subprocess.run(
            ['/usr/bin/nm', str(PROGRAM)], env=self.environment,
            capture_output=True, timeout=5, check=True).stdout
        self.assertNotIn(b'cmd_env_spec', host_symbols)
        symbols = subprocess.run(
            ['/usr/bin/nm', '-D', '--defined-only',
             str(CATALOG.parent / ('env-' + VERSION + '/lib/env.so'))],
            env=self.environment, capture_output=True, timeout=5,
            check=True).stdout.splitlines()
        self.assertEqual([line.split()[-1] for line in symbols],
                         [b'aishell_module_entry_v1'])
        self.assertFalse((ROOT / 'build/modules/env.so').exists())

    def test_output_failure(self):
        with open('/dev/full', 'wb') as output:
            for args in ([], ['--json'], ['--help']):
                result = subprocess.run(
                    [str(PROGRAM), '--no-mcp', '--catalog',
                     str(CATALOG), '--load', 'env', 'env', *args],
                    env=self.environment, cwd=self.home, stdout=output,
                    stderr=subprocess.PIPE, timeout=5)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(b'env:', result.stderr)

    def test_generated_synthetic_values(self):
        import random
        rng = random.Random(27)
        alphabet = 'ab ="\\\n\t é'
        for case in range(30):
            environment = {f'K{i:02}': ''.join(rng.choice(alphabet)
                           for _ in range(rng.randrange(40)))
                           for i in range(case)}
            plain = self.call([], environment=environment)
            expected = ''.join(k + '=' + v + '\n' for k, v in
                               sorted(environment.items())).encode()
            self.assertEqual((plain.returncode, plain.stdout, plain.stderr),
                             (0, expected, b''))
            structured = self.call(['--json'], environment=environment)
            self.assertEqual(structured.returncode, 0, structured.stderr)
            self.assertEqual(json.loads(structured.stdout),
                             {'env': environment})

    def test_sorted_listing(self):
        result = self.call([])
        expected = b''.join(k.encode() + b'=' + v.encode() + b'\n'
                            for k, v in sorted(self.environment.items()))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, expected)
        self.assertEqual(result.stderr, b'')


if __name__ == '__main__':
    unittest.main()
