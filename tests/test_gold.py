"""Check the local gold shell without authentication or a model request."""
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
CATALOG = Path(os.environ.get('AISHELL_TEST_CATALOG',
                              ROOT / 'build/catalog-0.4.28/catalog.json'))


class GoldTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.home = Path(self.temporary.name)
        self.env = dict(PATH=os.environ['PATH'], HOME=str(self.home),
                        TMPDIR=str(self.home), LC_ALL='C',
                        PYTHONDONTWRITEBYTECODE='1')

    def launch(self, target, data=b''):
        result = subprocess.run(['make', '-s', '-C', str(ROOT), target],
                                cwd=self.home, env=self.env, input=data,
                                capture_output=True, timeout=60)
        # The immutable catalog builder prints its published directory.
        prefix = os.fsencode(CATALOG.parent) + b'\n'
        self.assertTrue(result.stdout.startswith(prefix), result.stdout)
        result.stdout = result.stdout[len(prefix):]
        return result

    def test_actual_launch_selection_and_eof(self):
        available = json.loads(CATALOG.read_text())['packages']
        self.assertEqual(len(available), 27)
        for target, count in [('aishell', 27), ('aishell-blank', 0)]:
            result = self.launch(target, b'pkg loaded --json\n')
            self.assertEqual(result.returncode, 0, result.stderr)
            loaded = json.loads(result.stdout)
            self.assertEqual(len(loaded['packages']), count)
            if count:
                self.assertEqual([p['name'] for p in loaded['packages']],
                                 [p['name'] for p in available])
            self.assertEqual(self.launch(target).returncode, 0)

    def test_explicit_hello_in_blank_session(self):
        result = self.launch('aishell-blank',
                             b'pkg load hello\nhello --name Gold\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'Hello, Gold!\n')

    def test_both_targets_retain_terminal_prompt(self):
        for target in ('aishell', 'aishell-blank'):
            master, slave = pty.openpty()
            try:
                with subprocess.Popen(
                        ['make', '-s', '-C', str(ROOT), target],
                        cwd=self.home, env=self.env, stdin=slave,
                        stdout=slave, stderr=slave) as child:
                    os.close(slave)
                    slave = None
                    shown = bytearray()
                    deadline = time.monotonic() + 60
                    while not shown.endswith(b'$ '):
                        ready, _, _ = select.select(
                            [master], [], [],
                            max(0, deadline - time.monotonic()))
                        self.assertTrue(ready, shown)
                        shown.extend(os.read(master, 65536))
                    self.assertIn(b'Available packages:', shown)
                    os.write(master, b'exit\n')
                    self.assertEqual(child.wait(timeout=5), 0)
            finally:
                os.close(master)
                if slave is not None:
                    os.close(slave)

    def test_offline_proposal_requires_exact_confirmation(self):
        helper = self.home / 'helper'
        helper.write_text(
            '#!/usr/bin/python3\nimport json, sys\n'
            'json.load(sys.stdin)\n'
            'print(\'{"name":"hello","arguments":{"name":"Gold"}}\')\n')
        helper.chmod(0o700)
        env = dict(self.env, BNF_NL_HELPER=str(helper))
        command = [str(ROOT / 'build/aishell'), '--no-mcp', '--catalog',
                   str(CATALOG), '--load', 'hello']
        for answer in (b'no', b'yes'):
            result = subprocess.run(
                command, cwd=self.home, env=env,
                input=b'@ greet Gold\n' + answer + b'\n',
                capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(b'Type yes to run:', result.stderr)
            if answer == b'yes':
                self.assertIn(b'Hello, Gold!', result.stdout)
            else:
                self.assertNotIn(b'Hello, Gold!', result.stdout)


if __name__ == '__main__':
    unittest.main()
