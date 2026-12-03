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
            "with Path('helper-called').open('ab') as calls:\n"
            "    calls.write(b'\\0'.join(os.fsencode(x) for x in sys.argv[1:]) + b'\\n')\n"
            "assert 'PRIVATE_FIXTURE' not in os.environ\n"
            f'os.write(1, {output!r})\n' + tail + f'raise SystemExit({status})\n')
        self.helper.chmod(0o700)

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

    def host_config(self, enabled=True, loaded=True, helper_timeout=None):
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
        return dict(args=args, cwd=self.home, env=env)

    def run_host(self, data, **options):
        return subprocess.run(input=data, capture_output=True, timeout=5,
                              **self.host_config(**options))

    def assert_shown(self, proposal, result):
        self.assertIn(b'\n' + proposal + b'\n', b'\n' + result.stderr, result.stderr)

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
                    while b'\n' + PROPOSAL + b'\n' not in shown:
                        if not sel.select(max(0, deadline - time.monotonic())):
                            self.fail(f'No exact proposal before yes: {shown!r}')
                        chunk = os.read(host.stderr.fileno(), 4096)
                        self.assertTrue(chunk, shown)
                        shown.extend(chunk)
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
