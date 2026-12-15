"""No subscription or credentials are used by this deterministic suite."""
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import http.server
import threading
import subprocess
import os
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
SPEC = importlib.util.spec_from_file_location('codex_helper', ROOT / 'scripts/codex_helper.py')
CATALOG = {'tools': [{'name': 'list_files', 'description': 'List workspace files',
                     'inputSchema': {'type': 'object', 'properties': {
                         'path': {'type': 'string', 'minLength': 1}}, 'additionalProperties': False}}]}
PROPOSAL = {'name': 'list_files', 'arguments': {'path': '.'}}


class CodexHelperTests(unittest.TestCase):
    def test_cli_version_and_managed_config_fail_closed(self):
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        with patch.object(helper.subprocess, 'run') as call:
            call.return_value.returncode = 0
            call.return_value.stdout = b'codex-cli 0.172.0\n'
            with patch.object(helper.Path, 'exists', return_value=True):
                with self.assertRaises(ValueError):
                    helper.check_version()
            call.return_value.stdout = b'codex-cli 0.173.0\n'
            with self.assertRaises(ValueError):
                helper.check_version()

    def test_executable_entry_rejects_invalid_input_without_network(self):
        result = subprocess.run(['/usr/bin/python3', '-I', str(ROOT / 'scripts/codex_helper.py'), 'query'],
                                input=b'{}', capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b'')
        self.assertEqual(result.stderr, b'Codex helper: request or proposal rejected\n')

    def test_bounded_cli_transport_rejects_tool_events_and_bad_output(self):
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        self.assertTrue(hasattr(helper, 'request'), 'CLI transport is missing')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / 'stub.py'
            success = [{'type': 'thread.started', 'thread_id': 'offline'},
                       {'type': 'turn.started'},
                       {'type': 'item.completed', 'item': {'type': 'agent_message',
                           'text': json.dumps(PROPOSAL)}},
                       {'type': 'turn.completed', 'usage': {}}]
            cases = [(success, 0), (success, 7), (success[:-1], 0),
                     ([{'type': 'item.completed', 'item': {'type': 'command_execution',
                         'command': 'offline-secret-sentinel'}}] + success, 0),
                     ([{'type': 'error', 'message': 'offline-secret-sentinel'}], 0)]
            for events, code in cases:
                script.write_text('import sys\nprint(' + repr('\n'.join(json.dumps(e) for e in events)) + ')\nsys.exit(' + str(code) + ')\n')
                with patch.object(helper, 'command', return_value=['/usr/bin/python3', str(script)]), \
                     patch.object(helper, 'check_version'):
                    if events == success and code == 0:
                        self.assertEqual(helper.request('list files', CATALOG, root), PROPOSAL)
                    else:
                        with self.assertRaises(Exception):
                            helper.request('list files', CATALOG, root)
            script.write_text('import time\ntime.sleep(5)\n')
            with patch.object(helper, 'command', return_value=['/usr/bin/python3', str(script)]), \
                 patch.object(helper, 'check_version'), patch.object(helper, 'TIMEOUT', 0.1):
                with self.assertRaises(Exception):
                    helper.request('list files', CATALOG, root)
            script.write_text('print("x" * 65537)\n')
            with patch.object(helper, 'command', return_value=['/usr/bin/python3', str(script)]), \
                 patch.object(helper, 'check_version'):
                with self.assertRaises(Exception):
                    helper.request('list files', CATALOG, root)

    @unittest.skipUnless(Path('/usr/local/bin/codex').exists(), 'Codex CLI is not installed')
    def test_real_cli_offline_exposes_zero_tools(self):
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        self.assertTrue(hasattr(helper, 'command'), 'bounded CLI command is missing')
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            command = helper.command(root)
            (root / '.codex').mkdir()
            (root / '.codex/config.toml').write_text('developer_instructions = "PRIVATE_CONTEXT_SENTINEL"\n')
            (root / 'AGENTS.md').write_text('PRIVATE_CONTEXT_SENTINEL')
            for base in (root / '.codex/skills', root / '.agents/skills'):
                skill = base / 'private'
                skill.mkdir(parents=True)
                (skill / 'SKILL.md').write_text('---\nname: private\ndescription: PRIVATE_CONTEXT_SENTINEL\n---\nPRIVATE_CONTEXT_SENTINEL')
            self.assertIn('--ignore-user-config', command)
            self.assertIn('--ignore-rules', command)
            self.assertIn('--ephemeral', command)
            requests = []
            class Handler(http.server.BaseHTTPRequestHandler):
                def log_message(self, *args):
                    pass
                def do_POST(self):
                    body = self.rfile.read(int(self.headers['Content-Length']))
                    requests.append(json.loads(body))
                    message = json.dumps(PROPOSAL)
                    events = [
                        {'type': 'response.created', 'response': {'id': 'offline'}},
                        {'type': 'response.output_item.done', 'output_index': 0,
                         'item': {'id': 'msg', 'type': 'message', 'status': 'completed',
                                  'role': 'assistant', 'content': [
                                      {'type': 'output_text', 'text': message, 'annotations': []}]}},
                        {'type': 'response.completed', 'response': {'id': 'offline',
                         'status': 'completed', 'output': [],
                         'usage': {'input_tokens': 1, 'output_tokens': 1, 'total_tokens': 2}}}]
                    self.send_response(200)
                    self.send_header('Content-Type', 'text/event-stream')
                    self.end_headers()
                    for event in events:
                        self.wfile.write(('data: ' + json.dumps(event) + '\n\n').encode())
            server = http.server.HTTPServer(('127.0.0.1', 0), Handler)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                # Test-only local provider. HOME is empty; no real auth is loaded.
                command.extend(['-c', 'model_provider="offline"',
                                '-c', 'model_providers.offline.name="offline"',
                                '-c', 'model_providers.offline.base_url="http://127.0.0.1:' + str(server.server_port) + '"',
                                '-c', 'model_providers.offline.wire_api="responses"',
                                '-c', 'model_providers.offline.request_max_retries=0',
                                '-c', 'model_providers.offline.stream_max_retries=0'])
                result = subprocess.run(command + ['-'], input=json.dumps({
                    'query': 'list files $private', 'catalog': CATALOG}).encode(),
                    cwd=root, env={'HOME': str(root), 'PATH': '/usr/bin:/bin',
                                   'TMPDIR': str(root), 'LC_ALL': 'C'},
                    capture_output=True, timeout=25)
                self.assertEqual(result.returncode, 0, result.stderr.decode() + result.stdout.decode())
                self.assertEqual(len(requests), 1, result.stderr.decode())
                self.assertEqual(requests[0]['tools'], [])
                self.assertNotIn(str(root), json.dumps(requests[0]['input']))
                self.assertNotIn('environment_context', json.dumps(requests[0]['input']))
                self.assertNotIn('PRIVATE_CONTEXT_SENTINEL', json.dumps(requests))
                self.assertNotIn('offline-secret', json.dumps(requests))
            finally:
                server.shutdown()
                server.server_close()
                thread.join()

    def test_subscription_adapter_emits_only_valid_proposal(self):
        self.assertTrue(Path(SPEC.origin).exists(), 'Codex adapter is missing')
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        with tempfile.TemporaryDirectory() as tmp:
            calls = []
            def transport(query, catalog, runtime):
                calls.append((query, catalog))
                return PROPOSAL
            out, err = io.StringIO(), io.StringIO()
            status = helper.run(['list the files'], io.StringIO(json.dumps(CATALOG)),
                                out, err, Path(tmp), transport)
            self.assertEqual(status, 0, err.getvalue())
            self.assertEqual(json.loads(out.getvalue()), PROPOSAL)
            self.assertEqual(err.getvalue(), '')
            self.assertEqual(calls, [('list the files', CATALOG)])
            for bad in ({'name': 'shell', 'arguments': {}},
                        {'name': 'list_files', 'arguments': {'path': 7}}):
                out, err = io.StringIO(), io.StringIO()
                self.assertEqual(helper.run(['query'], io.StringIO(json.dumps(CATALOG)),
                                            out, err, Path(tmp), lambda *args: bad), 1)
                self.assertEqual(out.getvalue(), '')
                self.assertNotIn('shell', err.getvalue())


class SharedValidationTests(unittest.TestCase):
    def setUp(self):
        self.helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(self.helper)

    def test_helper_loads_without_an_api_adapter(self):
        with tempfile.TemporaryDirectory() as tmp:
            standalone = Path(tmp) / 'codex_helper.py'
            standalone.write_bytes(Path(SPEC.origin).read_bytes())
            spec = importlib.util.spec_from_file_location(
                'standalone', standalone)
            helper = importlib.util.module_from_spec(spec)
            try:
                spec.loader.exec_module(helper)
            except FileNotFoundError:
                self.fail('Codex helper requires another Python adapter')
            self.assertEqual(helper.validate(PROPOSAL, CATALOG),
                             json.dumps(PROPOSAL, separators=(',', ':')))

    def test_invalid_inputs_fail_before_transport(self):
        cases = [([], '{}'), (['', ], json.dumps(CATALOG)),
                 (['x' * 4097], json.dumps(CATALOG)),
                 (['a\0'], json.dumps(CATALOG)),
                 (['query'], '{}'), (['query'], '{"tools":[]}'),
                 (['query'], json.dumps({'tools': CATALOG['tools'] * 2})),
                 (['query'], ' ' * 24577),
                 (['query'], '{"tools":[],"tools":[]}')]
        for argv, text in cases:
            with self.subTest(argv=str(argv)[:20], text=text[:50]):
                calls = []
                out, err = io.StringIO(), io.StringIO()
                status = self.helper.run(
                    argv, io.StringIO(text), out, err, ROOT,
                    lambda *args: calls.append(args))
                self.assertEqual(status, 1)
                self.assertEqual(calls, [])
                self.assertEqual(out.getvalue(), '')
                self.assertEqual(err.getvalue(),
                                 'Codex helper: request or proposal rejected\n')

    def test_catalog_constraints_fail_closed(self):
        for change in ('unknown', 'pattern', 'type', 'name'):
            catalog = json.loads(json.dumps(CATALOG))
            tool = catalog['tools'][0]
            schema = tool['inputSchema']
            if change == 'unknown':
                schema['oneOf'] = []
            elif change == 'pattern':
                schema['properties']['path']['pattern'] = '.*'
            elif change == 'type':
                schema['properties']['path']['type'] = 'integer'
            else:
                tool['name'] = 'bad name'
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.helper.inputs(['query'], io.StringIO(json.dumps(catalog)))

    def test_invalid_proposals_and_failures_do_not_leak(self):
        invalid = ['', 'shell text',
                   {'name': 'evil', 'arguments': {}},
                   {'name': 'list_files', 'arguments': {'path': 7}},
                   {'name': 'list_files', 'arguments': {'path': ''}},
                   {'name': 'list_files', 'arguments': {'extra': 'x'}},
                   dict(PROPOSAL, extra=True),
                   {'name': 'list_files', 'arguments': {'path': 'x' * 4096}},
                   RuntimeError('offline-secret-sentinel')]
        for proposal in invalid:
            with self.subTest(proposal=str(proposal)[:80]):
                calls = []

                def transport(*args):
                    calls.append(args)
                    if isinstance(proposal, Exception):
                        raise proposal
                    return proposal

                out, err = io.StringIO(), io.StringIO()
                status = self.helper.run(
                    ['query'], io.StringIO(json.dumps(CATALOG)),
                    out, err, ROOT, transport)
                self.assertEqual(status, 1)
                self.assertEqual(out.getvalue(), '')
                self.assertEqual(err.getvalue(),
                                 'Codex helper: request or proposal rejected\n')
                self.assertEqual(len(calls), 1)

    def test_json_rejects_duplicate_keys(self):
        with self.assertRaisesRegex(ValueError, 'duplicate key'):
            self.helper.decode(
                '{"name":"list_files","name":"evil","arguments":{}}')

    def test_required_arguments_and_ascii_output(self):
        catalog = json.loads(json.dumps(CATALOG))
        catalog['tools'][0]['inputSchema']['required'] = ['path']
        with self.assertRaisesRegex(ValueError, 'argument keys'):
            self.helper.validate(
                {'name': 'list_files', 'arguments': {}}, catalog)
        proposal = {'name': 'list_files', 'arguments': {'path': 'caf\u00e9'}}
        line = self.helper.validate(proposal, catalog)
        self.assertTrue(line.isascii())
        self.assertEqual(json.loads(line), proposal)


if __name__ == '__main__':
    unittest.main()
