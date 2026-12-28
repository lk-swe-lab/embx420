"""Black-box tests of the laptop typed proposal protocol, with offline stubs."""
import json
import os
from pathlib import Path
import selectors
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell')).resolve()
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG']).resolve()
PROPOSAL = b'{ "name": "hello", "arguments": {"name": "Offline"} }'
RESULT = {'content': [{'type': 'text', 'text': 'Hello, Offline!\n'}]}


class NaturalInputStubAcceptance(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name)
        self.helper = self.home / 'local-helper'
        self.called = self.home / 'helper-called'

    def install_helper(self, output=PROPOSAL + b'\n', status=0, tail=''):
        self.helper.write_text(
            '#!/usr/bin/python3\n'
            'import os, sys\nfrom pathlib import Path\n'
            "Path('tool-snapshot').write_bytes(sys.stdin.buffer.read())\n"
            "with Path('helper-called').open('ab') as calls:\n"
            "    calls.write(b'\\0'.join(os.fsencode(x) for x in sys.argv[1:]) + b'\\n')\n"
            "assert 'PRIVATE_FIXTURE' not in os.environ\n"
            f'os.write(1, {output!r})\n' + tail + f'raise SystemExit({status})\n')
        self.helper.chmod(0o700)

    def test_terminal_prompt_is_dollar_and_batch_is_silent(self):
        import pty
        import select
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        with subprocess.Popen(stdin=slave, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, **self.host_config()) as host:
            os.close(slave)
            try:
                shown = bytearray()
                deadline = time.monotonic() + 3
                while not shown.endswith(b'$ '):
                    ready, _, _ = select.select([host.stderr], [], [],
                                                max(0, deadline - time.monotonic()))
                    self.assertTrue(ready, f'No dollar prompt: {shown!r}')
                    chunk = os.read(host.stderr.fileno(), 4096)
                    self.assertTrue(chunk, shown)
                    shown.extend(chunk)
                self.assertNotIn(b'main> ', shown)
                os.write(master, b'exit\n')
                out, err = host.communicate(timeout=3)
                self.assertEqual(host.returncode, 0, err)
                self.assertIn(b'Available packages:', out)
                self.assertNotIn(b'$ ', out)
            finally:
                if host.poll() is None:
                    host.kill()
        result = self.run_host(b'print batch\n')
        self.assertEqual(result.stdout, b'batch')
        self.assertEqual(result.stderr, b'')

    def test_waiting_feedback_is_flushed_before_helper_can_finish(self):
        self.helper.write_text(
            '#!/usr/bin/python3\nimport sys, time\nfrom pathlib import Path\n'
            "Path('tool-snapshot').write_bytes(sys.stdin.buffer.read())\n"
            "Path('helper-called').write_text('started')\n"
            "while not Path('release-helper').exists():\n    time.sleep(0.01)\n"
            f'sys.stdout.buffer.write({PROPOSAL + bytes([10])!r})\n')
        self.helper.chmod(0o700)
        with subprocess.Popen(stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE,
                              **self.host_config(helper_timeout='5000')) as host:
            try:
                host.stdin.write(b'@private query\n')
                host.stdin.flush()
                shown = bytearray()
                deadline = time.monotonic() + 2
                with selectors.DefaultSelector() as sel:
                    sel.register(host.stderr, selectors.EVENT_READ)
                    while b'@ waiting for model proposal...\n' not in shown:
                        self.assertTrue(sel.select(max(0, deadline - time.monotonic())),
                                        f'No waiting feedback while helper blocked: {shown!r}')
                        chunk = os.read(host.stderr.fileno(), 4096)
                        self.assertTrue(chunk, shown)
                        shown.extend(chunk)
                    self.assertNotIn(b'private query', shown)
                    while not self.called.exists():
                        self.assertLess(time.monotonic(), deadline,
                                        'Helper never reached its gate')
                        time.sleep(0.01)
                    self.assertNotIn(b'@ proposal:', shown)
                    sel.register(host.stdout, selectors.EVENT_READ)
                    self.assertNotIn(host.stdout,
                                     [key.fileobj for key, _ in sel.select(0)])
                self.assertFalse((self.home / 'release-helper').exists())
                (self.home / 'release-helper').touch()
                out, err = host.communicate(b'no\nprint next\n', timeout=5)
                shown.extend(err)
                self.assertEqual(host.returncode, 0, shown)
                self.assertEqual(out, b'next')
                self.assertEqual(shown.count(b'@ waiting for model proposal...\n'), 1)
                self.assertLess(shown.index(b'@ waiting'), shown.index(b'@ description:'))
                self.assert_shown(PROPOSAL,
                                  subprocess.CompletedProcess([], 0, stderr=bytes(shown)))
                self.assertNotIn(b'@ execution status:', shown)
                self.assertNotIn(b'$ ', shown)
            finally:
                (self.home / 'release-helper').touch()
                if host.poll() is None:
                    try:
                        host.communicate(timeout=6)
                    except subprocess.TimeoutExpired:
                        host.kill()

    def test_explicit_mcp_start_preserves_terminal_stdin(self):
        import pty
        import select
        run = self.home / 'r'
        run.mkdir(mode=0o700)
        workspace = self.home / 'w'
        workspace.mkdir(mode=0o700)
        token = os.urandom(32)
        for name in ('server.token', 'relay.token'):
            path = run / name
            path.write_bytes(token)
            path.chmod(0o600)
        proposal = b'{"name":"list_files","arguments":{"path":"."}}'
        self.install_helper(proposal + b'\n')
        options = dict(loaded=False, extra_args=['--load', 'ls',
                       '--mcp-start', str(run), str(workspace)])
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        with subprocess.Popen(stdin=slave, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE,
                              **self.host_config(**options)) as host:
            os.close(slave)
            shown = bytearray()
            def until(marker):
                deadline = time.monotonic() + 3
                while marker not in shown:
                    ready, _, _ = select.select([host.stderr], [], [],
                                                max(0, deadline - time.monotonic()))
                    self.assertTrue(ready, shown)
                    chunk = os.read(host.stderr.fileno(), 4096)
                    self.assertTrue(chunk, shown)
                    shown.extend(chunk)
            try:
                until(b'$ ')
                os.write(master, b'@ list files\n')
                until(b'Type yes to run: ')
                self.assert_shown(proposal,
                                  subprocess.CompletedProcess([], 0, stderr=bytes(shown)))
                self.assertIn(b'@ waiting for model proposal...\n', shown)
                os.write(master, b'no\nexit\n')
                out, err = host.communicate(timeout=5)
                shown.extend(err)
                self.assertEqual(host.returncode, 0, shown)
                self.assertNotIn(b'@ execution status:', shown)
                self.assertNotIn(b'"result":', out)
                self.assertIn(b'@ declined\n$ ', shown)
            finally:
                if host.poll() is None:
                    host.kill()
        result = self.run_host(b'@query\nno\n', **options)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'')
        self.assertNotIn(b'$ ', result.stderr)
        self.assertFalse((run / 'mcp.sock').exists())

    def test_mcp_start_rejects_missing_duplicate_and_nonloop_arguments(self):
        for args in (['--mcp-start'], ['--mcp-start', 'r'],
                     ['--mcp-start', 'r', 'w', '--mcp-start', 'r', 'w'],
                     ['--mcp-start', 'r', 'w', '--available-json'],
                     ['--mcp-start', 'r', 'w', 'print', 'not executed']):
            with self.subTest(args=args):
                result = self.run_host(b'', extra_args=args)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, b'')
        result = self.run_host(b'print not executed\n',
                               extra_args=['--mcp-start', 'missing', 'missing'])
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_configured_timeout_allows_a_bounded_network_helper(self):
        self.install_helper(tail='import time\ntime.sleep(1.1)\n')
        result = self.run_host(b'@query\nyes\n', helper_timeout='2500')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['result'], RESULT)
        self.assert_closed(self.run_host(b'@query\nyes\n'))

    def test_invalid_timeout_never_starts_helper(self):
        self.install_helper()
        for value in ('', '0', '-1', '120001', '99999999999999', '1.5', ' 1000', '1000x'):
            with self.subTest(value=value):
                self.assert_closed(self.run_host(b'@query\nyes\n', helper_timeout=value))
                self.assertFalse(self.called.exists())
        for value in ('1', '120000'):
            self.assertEqual(self.run_host(b'print ok\n', helper_timeout=value).stdout, b'ok')

    def host_config(self, enabled=True, loaded=True, helper_timeout=None,
                    extra_args=()):
        env = {'HOME': str(self.home), 'PATH': '/nonexistent', 'LC_ALL': 'C',
               'PRIVATE_FIXTURE': 'not for helper'}
        if helper_timeout is not None:
            env['BNF_NL_TIMEOUT_MS'] = helper_timeout
        if enabled:
            env['BNF_NL_HELPER'] = str(self.helper)
        args = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
                '--external', 'mark=/usr/bin/touch',
                '--external', 'print=/usr/bin/printf']
        if loaded:
            args.extend(['--load', 'hello'])
        args.extend(extra_args)
        return dict(args=args, cwd=self.home, env=env)

    def run_host(self, data, **options):
        return subprocess.run(input=data, capture_output=True, timeout=5,
                              **self.host_config(**options))

    def assert_shown(self, proposal, result):
        self.assertIn(b'\n' + proposal + b'\n', b'\n' + result.stderr, result.stderr)
        tools = json.loads((self.home / 'tool-snapshot').read_bytes())['tools']
        selected = next(tool for tool in tools
                        if tool['name'] == json.loads(proposal)['name'])
        expected = (b'@ description:\n' + selected['description'].encode()
                    + b'\n@ proposal:\n' + proposal + b'\nType yes to run: ')
        self.assertIn(expected, result.stderr)

    def test_selected_description_comes_from_live_catalog(self):
        for name in ('hello', 'pkg_list'):
            with self.subTest(name=name):
                proposal = json.dumps({'name': name, 'arguments': {}}).encode()
                self.install_helper(proposal + b'\n')
                result = self.run_host(b'@query\nno\nprint next\n')
                self.assert_shown(proposal, result)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, b'next')
                self.assertIn(b'@ declined\n', result.stderr)

    def test_description_display_escapes_terminal_controls(self):
        source = self.home / 'confirm.c'
        driver = self.home / 'confirm'
        source.write_text('''
#include "shell.h" /* shell_confirm_proposal. */
/* Purpose: Exercise the real confirmation display with supplied metadata.
 * Args: argv contains the proposal and description; argc counts them.
 * Rets: 0 on approval, 7 on refusal, 2 on bad fixture arguments.
 */
int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    return shell_confirm_proposal(argv[1], argv[2]) == 1 ? 0 : 7;
}
''')
        flags = ['-fsanitize=address,undefined', '-no-pie'] if (
            'ASAN_OPTIONS' in os.environ) else []
        subprocess.run(['cc', '-std=c17', '-Wall', '-Wextra', '-Werror',
                        '-ffunction-sections', '-fdata-sections',
                        '-Wl,--gc-sections', '-Isrc', *flags, str(source),
                        'src/shell_input.c', '-o', str(driver)],
                       cwd=ROOT, check=True, capture_output=True)
        description = b'Live ' + bytes(range(1, 32)) + b'\x7f\xc2\x9b\xe2\x80\xae end'
        safe = b''.join(bytes([c]) if 32 <= c <= 126 else
                        f'\\x{c:02x}'.encode() for c in description)
        result = subprocess.run([os.fsencode(driver), PROPOSAL, description],
                                input=b'no\n', capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertEqual(result.stdout, b'')
        self.assertEqual(result.stderr, b'@ description:\n' + safe
                         + b'\n@ proposal:\n' + PROPOSAL
                         + b'\nType yes to run: @ declined\n')

    def test_workspace_listing_description_comes_from_live_catalog(self):
        run = self.home / 'r'
        run.mkdir(mode=0o700)
        workspace = self.home / 'w'
        workspace.mkdir(mode=0o700)
        token = os.urandom(32)
        for name in ('server.token', 'relay.token'):
            path = run / name
            path.write_bytes(token)
            path.chmod(0o600)
        proposal = b'{"name":"list_files","arguments":{"path":"."}}'
        self.install_helper(proposal + b'\n')
        result = self.run_host(b'mcp start r w\n@query\nno\n', loaded=False,
                               extra_args=['--load', 'ls'])
        self.assert_shown(proposal, result)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'')
        self.assertNotIn(b'@ execution status:', result.stderr)

    def assert_closed(self, result):
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b'')
        self.assertFalse((self.home / 'reply').exists())

    def test_exact_proposal_precedes_one_typed_result(self):
        self.install_helper()
        with subprocess.Popen(stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, **self.host_config()) as host:
            try:
                host.stdin.write(b'@please greet\n')
                host.stdin.flush()
                shown = bytearray(b'\n')
                deadline = time.monotonic() + 3
                with selectors.DefaultSelector() as sel:
                    sel.register(host.stderr, selectors.EVENT_READ)
                    while b'Type yes to run: ' not in shown:
                        if not sel.select(max(0, deadline - time.monotonic())):
                            self.fail(f'No exact proposal before yes: {shown!r}')
                        chunk = os.read(host.stderr.fileno(), 4096)
                        self.assertTrue(chunk, shown)
                        shown.extend(chunk)
                    self.assert_shown(PROPOSAL,
                                      subprocess.CompletedProcess([], 0,
                                                                  stderr=bytes(shown)))
                    sel.register(host.stdout, selectors.EVENT_READ)
                    self.assertNotIn(host.stdout, [key.fileobj for key, _ in sel.select(0)])
                out, err = host.communicate(b'yes\nprint next\n', timeout=5)
                self.assertEqual(host.returncode, 0, bytes(shown) + err)
                response, following = out.split(b'\n', 1)
                self.assertEqual(json.loads(response)['result'], RESULT)
                self.assertEqual(following, b'next')
                self.assertEqual(self.called.read_bytes(), b'please greet\n')
            finally:
                if host.poll() is None:
                    host.kill()

    def test_query_is_one_literal_argument(self):
        self.install_helper()
        query = b'  spaces ; $HOME `words` "quoted" @ ! '
        result = self.run_host(b'@' + query + b'\nyes\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.called.read_bytes(), query + b'\n')

    def test_refusal_consumes_exactly_one_line(self):
        self.install_helper()
        for answer in (b'no', b'YES', b'y', b'yes ', b' yes', b'', b'mark reply'):
            with self.subTest(answer=answer):
                result = self.run_host(b'@query\n' + answer + b'\nprint next\n')
                self.assert_shown(PROPOSAL, result)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout, b'next')
                self.assertFalse((self.home / 'reply').exists())

    def test_eof_and_unterminated_yes_do_not_confirm(self):
        self.install_helper()
        for reply in (b'', b'yes'):
            result = self.run_host(b'@query\n' + reply)
            self.assert_shown(PROPOSAL, result)
            self.assertEqual(result.stdout, b'')

    def test_offline_stub_is_repeatable_and_still_needs_yes(self):
        self.install_helper()
        outputs = []
        for reply in (b'no', b'yes', b'yes'):
            result = self.run_host(b'@model unavailable\n' + reply + b'\n')
            self.assert_shown(PROPOSAL, result)
            self.assertEqual(result.returncode, 0, result.stderr)
            outputs.append(result.stdout)
        self.assertEqual(outputs[0], b'')
        self.assertEqual(outputs[1], outputs[2])
        self.assertEqual(json.loads(outputs[1])['result'], RESULT)
        self.assertEqual(self.called.read_bytes(), b'model unavailable\n' * 3)

    def test_helper_exit_failure_does_not_offer_a_host_fallback(self):
        self.install_helper(status=7)
        result = self.run_host(b'@query\nmark reply\n')
        self.assert_closed(result)
        self.assertNotIn(PROPOSAL, result.stderr)

    def test_unsafe_or_invalid_proposal_is_not_offered(self):
        proposals = (
            b'', b'hello', b'@query', b'print hit|mark reply',
            PROPOSAL + b'\x1b[2J', PROPOSAL + b'\0', PROPOSAL + b'\n{}',
            PROPOSAL.ljust(4097), b'[' + PROPOSAL + b']',
            b'{"name":"hello","name":"pkg_list","arguments":{}}',
            b'{"name":"hello","arguments":{"name":7}}',
            b'{"name":"hello","arguments":{"other":"x"}}',
            b'{"name":"pkg_list","arguments":{"name":"x"}}',
            b'{"name":"hello","arguments":{},"extra":true}',
            b'{"name":"hello","arguments":null}',
            b'{"name":"list_files","arguments":{"path":".."}}',
            b'{"name":"pkg_activate","arguments":{}}',
            b'{"name":"mark","arguments":{}}',
            b'{"name":"unknown","arguments":{}}',
        )
        for output in proposals:
            with self.subTest(output=output[:80]):
                self.install_helper(output + b'\n')
                result = self.run_host(b'@query\nmark reply\n')
                self.assert_closed(result)
                self.assertNotIn(b'Type yes', result.stderr)
                self.assertNotIn(b'\x1b', result.stderr)

    def test_unexposed_tool_cannot_be_proposed(self):
        self.install_helper()
        result = self.run_host(b'@query\nmark reply\n', loaded=False)
        self.assert_closed(result)
        self.assertNotIn(b'Type yes', result.stderr)

    def test_exact_limits_preserve_query_and_proposal_bytes(self):
        query = b'q' * 4096
        proposal = PROPOSAL.ljust(4096)
        self.install_helper(proposal + b'\n')
        result = self.run_host(b'@' + query + b'\nyes\n')
        self.assert_shown(proposal, result)
        self.assertEqual(json.loads(result.stdout)['result'], RESULT)
        self.assertEqual(self.called.read_bytes(), query + b'\n')

    def test_invalid_query_never_calls_helper(self):
        self.install_helper()
        for query in (b'', b'q' * 4097, b'a\0', b'q' * 65536):
            with self.subTest(size=len(query)):
                self.assert_closed(self.run_host(b'@' + query + b'\nmark reply\n'))
                self.assertFalse(self.called.exists())

    def test_invalid_confirmation_stops_input(self):
        self.install_helper()
        for reply in (b'yes\0', b'y' * 4097):
            result = self.run_host(b'@query\n' + reply + b'\nmark reply\n')
            self.assert_closed(result)
            self.assert_shown(PROPOSAL, result)

    def test_helper_that_closes_stdout_must_still_exit(self):
        self.install_helper(tail='os.close(1)\nimport time\ntime.sleep(30)\n')
        result = self.run_host(b'@query\nmark reply\n')
        self.assert_closed(result)
        self.assertNotIn(PROPOSAL, result.stderr)

    def test_missing_opt_in_fails_closed(self):
        self.install_helper()
        self.assert_closed(self.run_host(b'@query\nmark reply\n', enabled=False))
        self.assertFalse(self.called.exists())

    def test_ordinary_argument_does_not_invoke_helper(self):
        self.install_helper()
        result = self.run_host(b'print @literal\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'@literal')
        self.assertFalse(self.called.exists())


if __name__ == '__main__':
    unittest.main()
