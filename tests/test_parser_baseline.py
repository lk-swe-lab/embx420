"""Characterize the main AiShell CLI before replacing its manual parser."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM',
                             ROOT / 'build/aishell')).resolve()


class ParserBaseline(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.catalog = self.home / 'catalog.json'
        self.catalog.write_text('{"schema_version": 1, "packages": []}\n')
        self.marker = self.home / 'started'

    def run_host(self, data, *args):
        env = {'HOME': str(self.home), 'PATH': '/nonexistent', 'LC_ALL': 'C'}
        return subprocess.run(
            [str(PROGRAM), '--no-mcp', '--catalog', str(self.catalog),
             '--external', 'print=/usr/bin/printf',
             '--external', 'mark=/usr/bin/touch',
             '--external', 'copy=/usr/bin/cat', *args],
            input=data, capture_output=True, cwd=self.home, env=env, timeout=5)

    def test_literal_argument_bytes_survive_parsing(self):
        result = self.run_host(
            rb'''print '%s\0' '' "" a" b"'c' 'a\b' "a\ b" a\ b 'a|b' '''
            rb'''\| \& \; \< \> if then fi $HOME `literal` x=y @word''' + b'\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        self.assertEqual(result.stdout.split(b'\0'), [
            b'', b'', b'a bc', b'a\\b', b'a b', b'a b', b'a|b', b'|', b'&',
            b';', b'<', b'>', b'if', b'then', b'fi', b'$HOME', b'`literal`',
            b'x=y', b'@word', b'',
        ])

    def test_reserved_word_can_name_a_registered_command(self):
        result = self.run_host(b'if literal\n', '--external',
                               'if=/usr/bin/printf')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'literal')

    def test_one_shot_argv_is_not_reparsed_as_shell_source(self):
        result = self.run_host(b'', 'print', r'%s\0', '', 'two words', '|',
                               r'\x', '"quoted"')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'\0two words\0|\0\\x\0"quoted"\0')

    def test_pipeline_keeps_quoted_and_escaped_bars_literal(self):
        result = self.run_host(b"print '%s\\n' 'a|b' a\\|b|copy\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'a|b\na|b\n')

    def test_malformed_pipeline_does_not_run_valid_prefix(self):
        for tail in (b'|', b'|| copy', b'| copy "', b'| copy \\'):
            with self.subTest(tail=tail):
                result = self.run_host(b'mark started ' + tail + b'\n:quit\n')
                self.assertFalse(self.marker.exists(), result.stderr)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn(b'syntax error', result.stderr)
                self.assertEqual(result.stdout, b'')

    def test_preflight_rejects_state_control_before_any_stage_runs(self):
        result = self.run_host(b'mark started | copy | :loaded\n:quit\n')
        self.assertFalse(self.marker.exists(), result.stderr)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn(b'cannot use a pipeline', result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_preflight_rejects_unknown_stage_before_any_stage_runs(self):
        result = self.run_host(b'mark started | copy | missing\n:quit\n')
        self.assertFalse(self.marker.exists(), result.stderr)
        self.assertEqual(result.returncode, 127, result.stderr)
        self.assertIn(b'unknown command in pipeline', result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_pipeline_at_stage_limit_runs_but_one_more_runs_no_stage(self):
        prefix = b'mark started' + b'|copy' * 31
        over = self.run_host(prefix + b'|copy\n:quit\n')
        self.assertFalse(self.marker.exists(), over.stderr)
        self.assertEqual(over.returncode, 2, over.stderr)
        self.assertIn(b'syntax error', over.stderr)
        self.assertEqual(over.stdout, b'')

        at = self.run_host(prefix + b'\n:quit\n')
        self.assertEqual(at.returncode, 0, at.stderr)
        self.assertEqual(at.stderr, b'')
        self.assertEqual(at.stdout, b'')
        self.assertTrue(self.marker.is_file(), 'valid prefix must create marker')

    def test_blank_lines_and_quit_keep_final_stage_status(self):
        result = self.run_host(b'print data | fail\n\t \n:quit\nprint leaked\n',
                               '--external', 'fail=/usr/bin/false')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_binary_pipeline_owns_stdin_until_eof(self):
        data = bytes(range(256)) * 1024
        result = self.run_host(b'copy|copy\n' + data)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        self.assertEqual(result.stdout, data)

    def test_bounded_stdin_consumer_leaves_next_command_unread(self):
        result = self.run_host(b'first -c 4|copy\n\x00\xff\nXprint next',
                               '--external', 'first=/usr/bin/head')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        self.assertEqual(result.stdout, b'\x00\xff\nXnext')

    def test_reader_rejects_nul_line_and_resumes_at_next_line(self):
        result = self.run_host(b'print leak\x00bad\nprint next\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b'NUL byte', result.stderr)
        self.assertEqual(result.stdout, b'next')


if __name__ == '__main__':
    unittest.main()
