"""Check exported help through the real command entry points."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import BinaryIO
import unittest

NAMES = ('hello', 'ls', 'stat', 'cat')
OPTIONS = {'hello': 'name', 'ls': 'all', 'stat': 'dereference', 'cat': 'number'}
COUNTS = {'hello': [], 'ls': [(0, 1)], 'stat': [(1, 1)], 'cat': [(0, None)]}


class ExportHelpTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='help-export-')
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.env = dict(HOME=tmp.name, PATH=tmp.name, LC_ALL='C')

    def cli(self, *argv, script=None, stdout: int | BinaryIO = subprocess.PIPE):
        return subprocess.run(argv, input=script or '', text=True, stdout=stdout,
                              stderr=subprocess.PIPE, cwd=self.root,
                              env=self.env, timeout=5)

    def success(self, result):
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stderr, '')
        return result.stdout

    def test_json_describes_operation_arguments_and_options(self):
        for name in NAMES:
            with self.subTest(command=name):
                obj = json.loads(self.success(self.cli(
                    CONFIG.bin_dir / name, '--help-json')))
                self.assertEqual(obj['name'], name)
                self.assertTrue(obj['summary'])
                self.assertTrue(obj['long_help'])
                self.assertTrue(obj['usage'].startswith(name + ' '))
                self.assertEqual([(arg['min_count'], arg['max_count'])
                                  for arg in obj['arguments']], COUNTS[name])
                self.assertIn(OPTIONS[name], {flag for option in obj['options']
                                              for flag in option['long']})

    def test_markdown_contains_real_help(self):
        for name in NAMES:
            with self.subTest(command=name):
                binary = CONFIG.bin_dir / name
                usage = self.success(self.cli(binary, '--help'))
                markdown = self.success(self.cli(binary, '--help-md'))
                self.assertTrue(markdown.startswith(f'# {name}\n'))
                self.assertIn('## Usage', markdown)
                self.assertIn(f'--{OPTIONS[name]}', markdown)
                for line in usage.splitlines():
                    if f'--{OPTIONS[name]}' in line:
                        self.assertIn(line.strip(), markdown)

    def test_display_flags_do_not_take_operands(self):
        for name in NAMES:
            for flag in ('--help-json', '--help-md'):
                with self.subTest(command=name, flag=flag):
                    result = self.cli(CONFIG.bin_dir / name, flag, 'missing')
                    self.assertEqual(result.returncode, 2, result)
                    self.assertEqual(result.stdout, '')
                    self.assertTrue(result.stderr)
        (self.root / '--help-json').write_text('literal file\n')
        literal = self.cli(CONFIG.bin_dir / 'cat', '--', '--help-json')
        self.assertEqual(self.success(literal), 'literal file\n')
        literal = self.cli(CONFIG.bin_dir / 'hello', '--name', '--help-json')
        self.assertEqual(self.success(literal), 'Hello, --help-json!\n')

    def test_output_failures_return_error(self):
        for flag in ('--help-md', '--help-json'):
            with self.subTest(flag=flag), open('/dev/full', 'wb') as sink:
                result = self.cli(CONFIG.bin_dir / 'hello', flag, stdout=sink)
                self.assertEqual(result.returncode, 1, result)
                self.assertTrue(result.stderr)

    def test_bnfc_matches_standalone_and_discovery(self):
        if not CONFIG.bnfc:
            self.skipTest('BNFC shell not selected')
        for name in NAMES:
            for flag in ('--help-md', '--help-json'):
                with self.subTest(command=name, flag=flag):
                    expected = self.success(self.cli(CONFIG.bin_dir / name, flag))
                    actual = self.success(self.cli(CONFIG.bnfc,
                                                   script=f'{name} {flag}\n'))
                    self.assertEqual(actual, expected)
                    if flag == '--help-json':
                        entry = self.success(self.cli(CONFIG.bnfc,
                                                       '--describe-json', name))
                        self.assertEqual(json.loads(entry), json.loads(actual))
        script = 'cat --help-json\necho next\n'
        self.assertTrue(self.success(self.cli(CONFIG.bnfc, script=script))
                        .endswith('next\n'))

    def test_non_bnfc_host_matches_standalone(self):
        if not CONFIG.host:
            self.skipTest('AiShell host not selected')
        for name in NAMES:
            for flag in ('--help-md', '--help-json'):
                with self.subTest(command=name, flag=flag):
                    expected = self.success(self.cli(CONFIG.bin_dir / name, flag))
                    actual = self.success(self.cli(CONFIG.host, '--catalog',
                                                   CONFIG.catalog, '--load',
                                                   name, name, flag))
                    self.assertEqual(actual, expected)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    for option in ('bin-dir', 'bnfc', 'host', 'catalog'):
        parser.add_argument('--' + option, type=lambda p: Path(p).resolve(),
                            required=option == 'bin-dir')
    CONFIG, rest = parser.parse_known_args()
    if CONFIG.host and not CONFIG.catalog:
        parser.error('--host requires --catalog')
    unittest.main(argv=[sys.argv[0], *rest])
