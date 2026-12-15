"""Check parent export with private, synthetic process environments."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG'])
PROGRAM = Path(os.environ.get('AISHELL_EXPORT_TEST_PROGRAM',
                              ROOT / 'build/aishell'))


class ExportTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.home = Path(self.tmp.name)
        self.env = dict(PATH='/usr/bin:/bin', LC_ALL='C',
                        HOME=str(self.home), TMPDIR=str(self.home),
                        FIX28_MARKER='before')

    def call(self, data):
        return subprocess.run(
            [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
             '--load', 'env'], input=data, env=self.env,
            cwd=self.home, capture_output=True, timeout=8)

    def test_parent_assignment(self):
        result = self.call(b'pkg load export\n'
                           b'export FIX28_MARKER=after\nenv --json\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        self.assertEqual(json.loads(result.stdout),
                         {'env': dict(self.env, FIX28_MARKER='after')})

    def test_json_and_value_boundaries(self):
        for value in ('', 'a=b=c', 'two words', 'é'):
            with self.subTest(value=value):
                data = ('pkg load export\nexport --json "KEY=' + value +
                        '"\nenv --json\n').encode()
                result = self.call(data)
                self.assertEqual(result.returncode, 0, result.stderr)
                rows = [json.loads(line)
                        for line in result.stdout.splitlines()]
                expected = [dict(key='KEY', value=value, committed=True),
                            {'env': dict(self.env, KEY=value)}]
                self.assertEqual(rows, expected)

    def test_invalid_arguments_have_no_effect(self):
        for args in ('', 'KEY', '=x', '1KEY=x', 'K-EY=x', 'A=x B=y',
                     '--bogus KEY=x', '-h- KEY=x', '--json --json KEY=x',
                     'KEY=x --bad', '--help KEY', '--help A=x B=y'):
            with self.subTest(args=args):
                result = self.call(('pkg load export\nexport ' + args +
                                    '\nenv --json\n').encode())
                self.assertEqual(result.returncode, 0)
                self.assertIn(b'export:', result.stderr)
                self.assertEqual(json.loads(result.stdout), {'env': self.env})

    def test_help_and_load_boundaries(self):
        result = self.call(b'export KEY=x\n')
        self.assertEqual(result.returncode, 127)
        result = self.call(b'pkg load export\nexport --help KEY=x\n'
                           b'env --json\n')
        self.assertIn(b'Usage: export', result.stdout)
        self.assertEqual(json.loads(result.stdout.splitlines()[-1]),
                         {'env': self.env})

    def test_worker_syntax_has_no_effect(self):
        output = self.home / 'no-output'
        for syntax in ('export KEY=x &', 'export KEY=x | env',
                       'export KEY=x > ' + str(output)):
            result = self.call(('pkg load export\n' + syntax +
                                '\nenv --json\n').encode())
            self.assertTrue(result.stderr)
            self.assertEqual(json.loads(result.stdout), {'env': self.env})
            self.assertFalse(output.exists())

    def test_future_children_and_running_child(self):
        probe = self.home / 'probe'
        probe.write_text(
            '#!/usr/bin/python3\n'
            'import os, sys, time\nfrom pathlib import Path\n'
            "value = os.environ['FIX28_MARKER']\n"
            "if sys.argv[1] == 'wait':\n"
            "    Path('ready').touch()\n"
            "    end = time.monotonic() + 5\n"
            "    while not Path('release').exists():\n"
            "        assert time.monotonic() < end\n"
            "        time.sleep(0.01)\n"
            "Path(sys.argv[2]).write_text(value)\n")
        probe.chmod(0o700)
        command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
                   '--external', 'probe=' + str(probe), '--load', 'env',
                   '--load', 'export', '--load', 'cat']
        with subprocess.Popen(command, env=self.env, cwd=self.home,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as host:
            try:
                host.stdin.write(b'probe wait old &\n')
                host.stdin.flush()
                end = time.monotonic() + 4
                while not (self.home / 'ready').exists():
                    self.assertLess(time.monotonic(), end)
                    time.sleep(0.01)
                host.stdin.write(b'export FIX28_MARKER=after\n'
                                 b'probe now new\nprobe now pipeline | cat\n'
                                 b'export FIX28_JOINED=yes\n'
                                 b'probe now background &\nenv --json\n')
                host.stdin.flush()
                while not (self.home / 'background').exists():
                    self.assertLess(time.monotonic(), end)
                    time.sleep(0.01)
                (self.home / 'release').touch()
                out, err = host.communicate(timeout=5)
                self.assertEqual(host.returncode, 0, err)
                expected = dict(self.env, FIX28_MARKER='after',
                                FIX28_JOINED='yes')
                self.assertEqual(json.loads(out), {'env': expected})
                for name, value in [('old', 'before'), ('new', 'after'),
                                    ('pipeline', 'after'),
                                    ('background', 'after')]:
                    self.assertEqual((self.home / name).read_text(), value)
            finally:
                (self.home / 'release').touch()
                if host.poll() is None:
                    host.kill()
                    host.communicate()

    def test_helper_keeps_its_restricted_environment(self):
        helper = self.home / 'helper'
        helper.write_text(
            '#!/usr/bin/python3\n'
            'import json, os, sys\nfrom pathlib import Path\n'
            'sys.stdin.buffer.read()\n'
            "assert dict(os.environ) == "
            "{'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}\n"
            "Path('helper-ok').touch()\n"
            "print('{\"name\":\"hello\",\"arguments\":{}}')\n")
        helper.chmod(0o700)
        result = self.call(('pkg load export\npkg load hello\n'
                            'export BNF_NL_HELPER=' + str(helper) + '\n'
                            'export PATH=/not-used\n@local fixture\nno\n'
                            'env --json\n').encode())
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.home / 'helper-ok').exists(), result.stderr)
        self.assertEqual(json.loads(result.stdout),
                         {'env': dict(self.env, PATH='/not-used',
                                      BNF_NL_HELPER=str(helper))})

    def test_help_metadata_and_native_export(self):
        result = self.call(b'pkg load export\nexport --help\n')
        package = next(p for p in json.loads(CATALOG.read_text())['packages']
                       if p['name'] == 'export')
        root = CATALOG.parent / package['path']
        metadata = json.loads((root / 'metadata/commands.json').read_text())
        self.assertEqual(metadata['commands'][0]['usage'],
                         result.stdout.decode().rstrip('\n'))
        symbols = subprocess.run(
            ['/usr/bin/nm', '-D', '--defined-only',
             str(root / 'lib/export.so')],
            env=self.env, capture_output=True, check=True).stdout.splitlines()
        self.assertEqual([line.split()[-1] for line in symbols],
                         [b'aishell_module_entry_v1'])
        self.assertFalse((ROOT / 'build/modules/export.so').exists())

    def test_empty_and_home_less_environments(self):
        program = ROOT / ('build/aishell-env-test-asan' if
                          PROGRAM.name.endswith('-asan') else
                          'build/aishell-env-test')
        for environment in ({}, {'TMPDIR': str(self.home)}):
            result = subprocess.run(
                [str(program), '--no-mcp', '--catalog', str(CATALOG),
                 '--load', 'export', '--load', 'env'],
                input=b'export _A9=\nenv --json\n', env=environment,
                cwd=self.home, capture_output=True, timeout=8)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout),
                             {'env': dict(environment, _A9='')})

    def test_home_and_path_follow_the_approved_setting_policy(self):
        alternate = self.home / 'alternate'
        alternate.mkdir(mode=0o700)
        result = self.call(('pkg load export\npkg load cd\n'
                            'export HOME=' + str(alternate) + '\n'
                            'export PATH=/no-search\ncd\nenv --json\n'
                            'not-in-catalog\n').encode())
        self.assertEqual(result.returncode, 127)
        self.assertIn(b'unknown command', result.stderr)
        self.assertEqual(json.loads(result.stdout),
                         {'env': dict(self.env, HOME=str(alternate),
                                      PATH='/no-search')})


if __name__ == '__main__':
    unittest.main()
