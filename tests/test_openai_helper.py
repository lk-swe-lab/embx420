"""Offline tests; transport is replaced, never a real provider request."""
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import subprocess
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location('openai_helper', ROOT / 'scripts/openai_helper.py')
CATALOG = {'tools': [{'name': 'hello', 'description': 'Greet', 'inputSchema': {'type': 'object', 'additionalProperties': False,
    'properties': {'name': {'type': 'string', 'minLength': 1}}}}]}
PROPOSAL = {'name': 'hello', 'arguments': {'name': 'Offline'}}


class HelperTests(unittest.TestCase):
    def test_executable_rejects_invalid_input_without_loading_key(self):
        result = subprocess.run(['/usr/bin/python3', '-I', str(ROOT / 'scripts/openai_helper.py'), 'query'],
                                input=b'{}', capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stdout, b'')
        self.assertEqual(result.stderr, b'OpenAI helper: request or proposal rejected\n')

    def test_private_inputs_and_config_are_bounded_before_network(self):
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp)
            key = config / 'openai.key'
            key.write_text('offline-sentinel')
            key.chmod(0o600)
            for query, catalog in [('', CATALOG), ('x' * 4097, CATALOG),
                                   ('a\x00', CATALOG), ('query', {}),
                                   ('query', {'tools': []}),
                                   ('query', {'tools': CATALOG['tools'] * 2})]:
                with self.subTest(query=query[:20], catalog=catalog):
                    calls = []
                    status = helper.run([query], io.StringIO(json.dumps(catalog)),
                                        io.StringIO(), io.StringIO(), config,
                                        lambda *args: calls.append(1))
                    self.assertEqual(status, 1)
                    self.assertEqual(calls, [])
            for mode in (0o644, 0o660):
                key.chmod(mode)
                calls = []
                helper.run(['query'], io.StringIO(json.dumps(CATALOG)),
                           io.StringIO(), io.StringIO(), config,
                           lambda *args: calls.append(1))
                self.assertEqual(calls, [])
            key.chmod(0o600)
            (config / 'openai.json').write_text('{"model":"gpt-4.1-mini"}')
            (config / 'openai.json').chmod(0o600)
            calls = []
            def transport(secret, payload):
                calls.append(payload)
                self.assertFalse(payload['store'])
                self.assertEqual(payload['response_format'], {'type': 'json_object'})
                return {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(PROPOSAL)}}]}
            self.assertEqual(helper.run(['query'], io.StringIO(json.dumps(CATALOG)),
                                       io.StringIO(), io.StringIO(), config, transport), 0)
            self.assertEqual(len(calls), 1)

    def test_https_transport_is_fixed_bounded_and_never_retries(self):
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        self.assertTrue(hasattr(helper, 'request'), 'HTTPS transport is missing')
        for status, body in [(200, b'{"choices":[]}'), (302, b'private'),
                             (401, b'private'), (429, b'private'),
                             (500, b'private'), (200, b'x' * 65537),
                             (200, b'not JSON')]:
            with self.subTest(status=status, size=len(body)):
                with patch.object(helper.http.client, 'HTTPSConnection') as factory:
                    connection = factory.return_value
                    response = connection.getresponse.return_value
                    response.status = status
                    response.read.return_value = body
                    if status == 200 and body.startswith(b'{'):
                        self.assertEqual(helper.request('sentinel', {'store': False}), {'choices': []})
                    else:
                        with self.assertRaises(Exception):
                            helper.request('sentinel', {'store': False})
                    self.assertEqual(factory.call_count, 1)
                    self.assertEqual(factory.call_args.args, ('api.openai.com',))
                    self.assertLessEqual(factory.call_args.kwargs['timeout'], 20)
                    args, kwargs = connection.request.call_args
                    self.assertEqual(args[:2], ('POST', '/v1/chat/completions'))
                    self.assertEqual(kwargs['headers']['Authorization'], 'Bearer sentinel')
                    self.assertNotIn('sentinel', kwargs['body'].decode())
                    self.assertEqual(connection.request.call_count, 1)
                    if status == 200:
                        response.read.assert_called_once_with(65537)
                    else:
                        response.read.assert_not_called()
                    connection.close.assert_called_once()

    def test_provider_failures_and_invalid_proposals_fail_closed_without_leaks(self):
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp)
            (config / 'openai.key').write_text('offline-secret-sentinel')
            (config / 'openai.key').chmod(0o600)
            invalid = ['', 'shell text', '{"name":"hello","name":"evil","arguments":{}}',
                       {'name': 'evil', 'arguments': {}},
                       {'name': 'hello', 'arguments': {'name': 7}},
                       {'name': 'hello', 'arguments': {'name': ''}},
                       {'name': 'hello', 'arguments': {'extra': 'x'}},
                       {'name': 'hello', 'arguments': {}, 'extra': True},
                       {'name': 'hello', 'arguments': {'name': 'x' * 4096}}]
            responses = [RuntimeError('offline-secret-sentinel'), {},
                         {'choices': []}]
            for proposal in invalid:
                responses.append({'choices': [{'finish_reason': 'stop', 'message': {
                    'content': proposal if isinstance(proposal, str) else json.dumps(proposal)}}]})
            responses.append({'choices': [{'finish_reason': 'length', 'message': {
                'content': json.dumps(PROPOSAL)}}]})
            for response in responses:
                with self.subTest(response=str(response)[:80]):
                    calls = []
                    def transport(key, payload):
                        calls.append(1)
                        if isinstance(response, Exception):
                            raise response
                        return response
                    out, err = io.StringIO(), io.StringIO()
                    status = helper.run(['query'], io.StringIO(json.dumps(CATALOG)),
                                        out, err, config, transport)
                    self.assertEqual(status, 1)
                    self.assertEqual(out.getvalue(), '')
                    self.assertEqual(err.getvalue(), 'OpenAI helper: request or proposal rejected\n')
                    self.assertEqual(len(calls), 1)

    def test_one_proposal_uses_only_query_catalog_and_official_https(self):
        self.assertTrue(Path(SPEC.origin).exists(), 'OpenAI helper is missing')
        helper = importlib.util.module_from_spec(SPEC)
        SPEC.loader.exec_module(helper)
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp)
            (config / 'openai.key').write_text('offline-secret-sentinel\n')
            (config / 'openai.key').chmod(0o600)
            calls = []

            def transport(key, payload):
                calls.append(payload)
                self.assertEqual(key, 'offline-secret-sentinel')
                self.assertNotIn(key, json.dumps(payload))
                self.assertEqual(payload['model'], 'gpt-4.1-mini')
                self.assertEqual(payload['max_completion_tokens'], 256)
                self.assertEqual(json.loads(payload['messages'][1]['content']),
                                 {'query': 'greet Offline', 'catalog': CATALOG})
                return {'choices': [{'finish_reason': 'stop', 'message': {
                    'content': json.dumps(PROPOSAL)}}]}

            out, err = io.StringIO(), io.StringIO()
            status = helper.run(['greet Offline'], io.StringIO(json.dumps(CATALOG)),
                                out, err, config, transport)
            self.assertEqual(status, 0, err.getvalue())
            self.assertEqual(json.loads(out.getvalue()), PROPOSAL)
            self.assertEqual(err.getvalue(), '')
            self.assertEqual(len(calls), 1)


if __name__ == '__main__':
    unittest.main()
