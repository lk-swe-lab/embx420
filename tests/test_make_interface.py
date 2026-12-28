"""Check laptop Make targets without a compiler or provider request."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MAKE = shutil.which('make')


class MakeInterfaceTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        shutil.copyfile(ROOT / 'Makefile', self.root / 'Makefile')
        with (self.root / 'Makefile').open('a') as stream:
            stream.write('\n.PHONY: interface-query\ninterface-query:\n'
                         '\t@printf "%s\\n" "$(CC)" "$(CATALOG_FILE)"\n')
        (self.root / 'build').mkdir()
        (self.root / 'build/aishell').write_text(
            '#!/usr/bin/python3\nimport json, os, sys\n'
            'print(json.dumps({"argv":sys.argv[1:], "env":{k:os.environ.get(k) '
            'for k in ("AISHELL_CATALOG","BNF_NL_HELPER","BNF_NL_TIMEOUT_MS")}}))\n')
        (self.root / 'build/aishell').chmod(0o700)
        self.env = {'PATH': '/usr/bin:/bin', 'HOME': str(self.root), 'LC_ALL': 'C'}

    def make(self, *args, env=None):
        return subprocess.run([MAKE, '--no-print-directory', *args],
                              cwd=self.root, env=env or self.env,
                              capture_output=True, text=True, timeout=10)

    def query(self, *args, env=None):
        result = self.make('-s', 'interface-query', *args, env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.splitlines()

    def test_default_catalog_is_current_immutable_release(self):
        self.assertEqual(
            self.query()[1],
            str(self.root / 'build/catalog-0.4.37/catalog.json'))

    def test_default_build_includes_host_and_catalog(self):
        result = self.make('-qp')
        all_rule = next(line for line in result.stdout.splitlines()
                        if line.startswith('all:'))
        self.assertIn('build/aishell', all_rule)
        self.assertIn('catalog', all_rule)
        self.assertIn('.DEFAULT_GOAL := all', result.stdout)

    def test_compiler_default_and_explicit_overrides(self):
        expected = 'gcc-13' if shutil.which('gcc-13', path=self.env['PATH']) else 'cc'
        self.assertEqual(self.query()[0], expected)
        self.assertEqual(self.query('CC=chosen-compiler')[0], 'chosen-compiler')
        self.assertEqual(self.query(env=dict(self.env, CC='environment-compiler'))[0],
                         'environment-compiler')
        self.assertEqual(self.query(env=dict(self.env, PATH='/nonexistent'))[0], 'cc')
        self.assertEqual(self.query('-rR', env=dict(self.env, PATH='/nonexistent'))[0],
                         'cc')

    def test_launch_sets_absolute_paths_and_explicit_package_selection(self):
        names = ['hello', 'name with spaces', 'help']
        for output in ('build/catalog-0.4.37', 'build/catalog-9.8.7',
                       'build/private-catalog'):
            catalog = self.root / output / 'catalog.json'
            catalog.parent.mkdir(parents=True)
            catalog.write_text(json.dumps({'packages': [{'name': n} for n in names]}))
        for target in ('aishell', 'aishell-blank'):
          for overrides in ([], ['CATALOG_VERSION=9.8.7'],
                            ['CATALOG_OUTPUT=build/private-catalog']):
            with self.subTest(overrides=overrides):
                poisoned = dict(self.env, AISHELL_CATALOG='/wrong/catalog',
                                BNF_NL_HELPER='/wrong/helper', BNF_NL_TIMEOUT_MS='1')
                result = self.make('-s', '-o', 'all', target, *overrides,
                                   env=poisoned)
                self.assertEqual(result.returncode, 0, result.stderr)
                shown = json.loads(result.stdout)
                expected_catalog = self.query(*overrides)[1]
                self.assertEqual(shown['env'], {
                    'AISHELL_CATALOG': expected_catalog,
                    'BNF_NL_HELPER': str(self.root / 'scripts/codex_helper.py'),
                    'BNF_NL_TIMEOUT_MS': '120000'})
                self.assertEqual(shown['argv'],
                                 ['--load', 'all'] if target == 'aishell' else [])
                self.assertTrue(Path(expected_catalog).is_absolute())
        database = self.make('-qp').stdout
        for target in ('aishell', 'aishell-blank'):
            run_rules = [line for line in database.splitlines()
                         if line.startswith(target + ':')]
            self.assertTrue(run_rules, target + ' target is missing')
            self.assertIn('all', run_rules[0])

    def test_build_failure_does_not_launch_shell(self):
        with (self.root / 'Makefile').open('a') as stream:
            stream.write('\n.PHONY: interface-fail\nall: interface-fail\n'
                         'interface-fail:\n\t@false\n')
        for target in ('aishell', 'aishell-blank'):
            result = self.make('-s', '-o', 'build/aishell', '-o', 'catalog', target)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')

    def test_shell_failure_reaches_make(self):
        catalog = self.root / 'build/catalog-0.4.37/catalog.json'
        catalog.parent.mkdir(parents=True)
        catalog.write_text('{"packages":[]}')
        (self.root / 'build/aishell').write_text('#!/bin/sh\nexit 7\n')
        for target in ('aishell', 'aishell-blank'):
            result = self.make('-s', '-o', 'all', target)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Error 7', result.stderr)


if __name__ == '__main__':
    unittest.main()
