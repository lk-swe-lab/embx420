"""Exercise complete frames directly. The driver is not a transport."""
import fcntl
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from typing import Any

DRIVER = Path(sys.argv.pop(1)).resolve()
PIN = '2025-11-25'


def request(method, ident: int | str = 1, **extra) -> dict[str, Any]:
    return dict(jsonrpc='2.0', method=method, id=ident, **extra)


def notification(method, **extra):
    return dict(jsonrpc='2.0', method=method, **extra)


def initialize(offer: Any = PIN, ident=1):
    return request('initialize', ident, params={
        'protocolVersion': offer, 'capabilities': {},
        'clientInfo': {'name': 'direct-test', 'version': '1'},
    })


READY = (initialize(), notification('notifications/initialized'))


def call(ident: int | str = 6, **extra):
    return request('tools/call', ident, params={'name': 'pkg_list', **extra})


class McpProtocol(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix='mcp-')
        self.addCleanup(scratch.cleanup)
        self.home = Path(scratch.name)
        self.store = self.home / '.mysh/pkgs'
        self.env = {**os.environ, 'HOME': str(self.home), 'LC_ALL': 'C'}

    def raw(self, *frames):
        data = bytearray()
        for frame in frames:
            if not isinstance(frame, bytes):
                frame = json.dumps(frame).encode()
            data += struct.pack('=I', len(frame)) + frame
        run = subprocess.run([DRIVER], input=data, env=self.env, cwd=self.home,
                             capture_output=True, timeout=10)
        self.assertEqual((run.returncode, run.stderr), (0, b''), run)
        lines = run.stdout.split(b'\n')
        self.assertEqual(lines[-1], b'')
        self.assertEqual(len(lines), len(frames) + 1, run.stdout)
        return lines[:-1]

    def send(self, *frames) -> list[Any]:
        return [json.loads(line) if line and line not in (b'L', b'E')
                else line for line in self.raw(*frames)]

    def assert_error(self, response, code, ident=None):
        self.assertEqual(set(response), {'jsonrpc', 'id', 'error'})
        self.assertEqual(response['jsonrpc'], '2.0')
        self.assertEqual(response['error']['code'], code)
        self.assertIsInstance(response['error']['message'], str)
        self.assertEqual(type(response['id']), type(ident))
        self.assertEqual(response['id'], ident)

    def test_lifecycle_and_early_ping(self):
        tools = request('tools/list', 4)
        ping = request('ping', 0)
        ready = READY[1]
        replies = self.send(ping, ready, tools, initialize('2099-01-01'),
                            ping, tools, ready, ping, initialize(ident=5))
        self.assertEqual(replies[0], {'jsonrpc': '2.0', 'id': 0, 'result': {}})
        self.assertEqual(replies[1], b'')
        self.assert_error(replies[2], -32002, 4)
        hello = replies[3]
        self.assertEqual(hello['id'], 1)
        self.assertEqual(hello['result']['protocolVersion'], PIN)
        self.assertEqual(hello['result']['capabilities'], {'tools': {}})
        self.assertEqual(hello['result']['serverInfo']['name'], 'AiShell')
        self.assertEqual(replies[4], replies[0])
        self.assert_error(replies[5], -32002, 4)
        self.assertEqual(replies[6], b'')
        self.assertEqual(replies[7], replies[0])
        self.assert_error(replies[8], -32600, 5)

    def test_invalid_initialize_and_initialized_do_not_advance(self):
        invalid = initialize()
        del invalid['params']['clientInfo']['version']
        wrong_type = initialize(42)
        ready_with_id = request('notifications/initialized', 5)
        wrong_ready = notification('notifications/initialized', params=[])
        tools = request('tools/list', 4)
        replies = self.send(invalid, wrong_type, READY[1], tools, READY[0],
                            ready_with_id, wrong_ready, tools)
        self.assert_error(replies[0], -32602, 1)
        self.assert_error(replies[1], -32602, 1)
        self.assertEqual(replies[2], b'')
        self.assert_error(replies[3], -32002, 4)
        self.assertEqual(replies[4]['result']['protocolVersion'], PIN)
        self.assert_error(replies[5], -32600, 5)
        self.assert_error(replies[6], -32600)
        self.assert_error(replies[7], -32002, 4)

    def test_initialized_accepts_open_params_and_metadata(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        for params in ({'extension': {'value': 1}},
                       {'_meta': {'progressToken': {'opaque': True},
                                  'extension': ['value']}}):
            with self.subTest(params=params):
                notice = notification('notifications/initialized',
                                      params=params)
                invalid = notification('notifications/initialized',
                                       params={'_meta': []})
                early, init, before, ignored, pending, silent, ready = self.send(
                    notice, READY[0], request('tools/list', 2),
                    invalid, request('tools/list', 3),
                    notice, request('tools/list', 4))
                self.assertEqual((early, ignored, silent), (b'', b'', b''))
                self.assertEqual(init['result']['protocolVersion'], PIN)
                self.assert_error(before, -32002, 2)
                self.assert_error(pending, -32002, 3)
                self.assertEqual(ready['id'], 4)
                self.assertIn('result', ready)

    def locked_store(self):
        self.store.parent.mkdir(mode=0o700)
        self.store.mkdir(mode=0o700)
        lock = self.store / '.lock'
        lock.write_bytes(b'preserve the existing lock')
        lock.chmod(0o640)
        return lock

    def release(self, version):
        root = self.store / f'hello-{version}'
        root.mkdir(mode=0o700)
        for directory in ('docs', 'lib', 'metadata'):
            (root / directory).mkdir(mode=0o700)
        (root / 'docs/hello.md').write_text('# Hello\n')
        (root / 'lib/hello.so').write_bytes(b'not a loadable library')
        doc = {'schema_version': 2, 'package': 'hello', 'version': version,
               'commands': [{'name': 'hello', 'summary': 'Print hello.',
                             'long_help': 'Print hello.', 'usage': 'hello'}]}
        (root / 'metadata/commands.json').write_text(json.dumps(doc))
        manifest = {'schema_version': 3, 'name': 'hello', 'version': version,
                    'description': 'Print hello.', 'commands': ['hello'],
                    'files': ['docs/hello.md', 'lib/hello.so',
                              'metadata/commands.json'],
                    'docs': ['docs/hello.md'], 'dependencies': []}
        (root / 'pkg.json').write_text(json.dumps(manifest))

    def snapshot(self):
        result = {}
        for path in [self.home, *self.home.rglob('*')]:
            info = path.stat()
            data = path.read_bytes() if path.is_file() else None
            result[path] = (info.st_ino, info.st_mode, info.st_size,
                            info.st_mtime_ns, info.st_ctime_ns, data)
        return result

    def assert_rows(self, response, expected):
        result = response['result']
        self.assertFalse(result.get('isError', False))
        self.assertEqual(set(result['structuredContent']), {'rows'})
        self.assertCountEqual(result['structuredContent']['rows'], expected)
        (text,) = result['content']
        self.assertEqual(text['type'], 'text')
        self.assertEqual(json.loads(text['text']), result['structuredContent'])

    def assert_tool_error(self, response, ident: int | str = 6):
        self.assertEqual(set(response), {'id', 'jsonrpc', 'result'})
        self.assertEqual(response['id'], ident)
        result = response['result']
        self.assertEqual(set(result), {'isError', 'content'})
        self.assertIs(result['isError'], True)
        (text,) = result['content']
        self.assertEqual(text['type'], 'text')
        self.assertTrue(text['text'])
        return text['text']

    def test_discovery_reuses_operation_descriptor(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        _, silence, response = self.send(*READY, request('tools/list', 3))
        self.assertEqual(silence, b'')
        self.assertEqual(response['id'], 3)
        descriptor = json.loads(subprocess.check_output(
            [DRIVER, '--descriptor'], cwd=self.home, env=self.env, timeout=10))
        self.assertEqual(response['result'], {'tools': [descriptor]})
        self.assertEqual(descriptor['name'], 'pkg_list')
        self.assertIs(descriptor['inputSchema']['additionalProperties'], False)

    def test_call_absent_store_does_not_create_it(self):
        _, _, omitted, explicit = self.send(*READY, call(),
                                            call(7, arguments={}))
        self.assert_rows(omitted, [])
        self.assert_rows(explicit, [])
        self.assertEqual(list(self.home.iterdir()), [])

    def test_call_uses_real_read_only_inventory(self):
        self.locked_store()
        self.release('1.0.0')
        self.release('2.0.0')
        active = self.store / '.active'
        active.mkdir(mode=0o700)
        selection = active / 'hello'
        selection.write_text('2.0.0')
        selection.chmod(0o600)
        before = self.snapshot()
        _, _, response = self.send(*READY, call())
        self.assert_rows(response, [
            {'name': 'hello', 'version': '1.0.0', 'selection': 'retained'},
            {'name': 'hello', 'version': '2.0.0', 'selection': 'active'},
        ])
        self.assertEqual(self.snapshot(), before)

    def test_call_existing_store_without_lock_leaves_it_unchanged(self):
        self.locked_store().unlink()
        self.release('1.0.0')
        before = self.snapshot()
        _, _, response = self.send(*READY, call())
        self.assert_tool_error(response)
        self.assertEqual(self.snapshot(), before)

    def test_call_failures_are_tool_errors_with_no_partial_rows(self):
        lock = self.locked_store()
        for i in range(64):
            self.release(f'1.0.{i}')
        _, _, response = self.send(*READY, call())
        self.assertEqual(len(response['result']['structuredContent']['rows']),
                         64)
        self.release('1.0.64')
        before = self.snapshot()
        _, _, limited = self.send(*READY, call())
        with lock.open('r+b') as file:
            fcntl.lockf(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
            _, _, busy = self.send(*READY, call())
        self.assertNotEqual(self.assert_tool_error(limited),
                            self.assert_tool_error(busy))
        self.assertEqual(self.snapshot(), before)

    def test_call_rejects_non_object_arguments(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        for arguments in ([], None, 0, True, 'text'):
            with self.subTest(arguments=arguments):
                _, _, response = self.send(*READY, call(arguments=arguments))
                self.assert_error(response, -32602, 6)

    def test_call_validation_precedes_store_access(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        for arguments in ({'name': 'hello'}, {'': None}):
            with self.subTest(arguments=arguments):
                _, _, response = self.send(*READY, call(arguments=arguments))
                self.assert_tool_error(response)
        cases = [
            (request('tools/call', 6), -32602),
            (request('tools/call', 6, params={'name': None}), -32602),
            (request('tools/call', 6, params={'name': 'other'}), -32602),
            (call(task={}), -32602),
            (call(_meta={'progressToken': True}), -32602),
            (request('tools/list', 6, params={'cursor': 'x'}), -32602),
            (request('tools/list', 6, params={'cursor': False}), -32602),
            (request('list_tools', 6), -32601),
            (request('call_tool', 6), -32601),
        ]
        for frame, code in cases:
            with self.subTest(frame=frame):
                _, _, response = self.send(*READY, frame)
                self.assert_error(response, code, 6)

    def test_notifications_are_silent_and_never_dispatch(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        notices = [notification('notifications/initialized'),
                   notification('tools/call', params={'name': 'pkg_list'}),
                   notification('unknown'), notification('initialize'),
                   notification('notifications/cancelled',
                                params={'requestId': 2})]
        _, _, *replies = self.send(*READY, *notices, request('ping', 9))
        self.assertEqual(replies[:-1], [b''] * len(notices))
        self.assertEqual(replies[-1]['id'], 9)

    def test_strict_json_and_envelope_errors(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        for raw in (b'', b'{', b'{}{}', b'{\n"jsonrpc":"2.0"}',
                    b'"\xc0\xaf"', b'"\x00"', br'"\u0000"', br'"\ud800"',
                    br'{"id":1,"\u0069d":2}', b'[' * 17 + b']' * 17):
            with self.subTest(raw=raw):
                (reply,) = self.send(raw)
                self.assert_error(reply, -32700)
        ping = request('ping')
        for frame, ident in (([], None), (42, None), ({}, None),
                             ({**ping, 'id': None}, None),
                             ({**ping, 'id': True}, None),
                             ({**ping, 'id': 1.0}, None),
                             ({**ping, 'id': {}}, None),
                             ({**ping, 'method': 1}, 1),
                             ({**ping, 'jsonrpc': '1.0'}, 1),
                             ({**ping, 'params': []}, 1),
                             ({**ping, 'params': None}, 1),
                             ({**ping, 'result': {}}, 1),
                             ({**ping, 'extra': True}, 1)):
            with self.subTest(frame=frame):
                (reply,) = self.send(frame)
                self.assert_error(reply, -32600, ident)

    def test_nonrequest_responses_are_ignored(self):
        self.env['MCP_TEST_NO_STORE'] = '1'
        result = {'jsonrpc': '2.0', 'id': 1, 'result': {'name': 'pkg_list'}}
        error = {'jsonrpc': '2.0', 'error': {'code': -32600, 'message': 'bad'}}
        self.assertEqual(self.send(result, error, {**error, 'id': 'known'},
                                   {**error, 'id': None}), [b''] * 4)

    def test_null_id_requires_a_valid_error_response(self):
        result = {'jsonrpc': '2.0', 'id': None, 'result': {}}
        bad_error = {'jsonrpc': '2.0', 'id': None, 'error': {'code': -32600}}
        for reply in self.send(result, bad_error):
            self.assert_error(reply, -32600)

    def test_exact_lexical_ids_and_utf8_escaping(self):
        tail = b',"method":"ping"}'
        big = b'-' + b'9' * 4000
        base = b'{"jsonrpc":"2.0","id":'
        ident = 'snowman \u2603, rocket \U0001f680, quote " \\ \n\r\t\x01'
        zero, number, string, rejected = self.raw(
            base + b'-0' + tail, base + big + tail,
            request('ping', ident), base + b'1e0' + tail)
        self.assertIn(b'"id":-0,', zero)
        self.assertIn(b'"id":' + big + b',', number)
        self.assertEqual(json.loads(string)['id'], ident)
        self.assert_error(json.loads(rejected), -32600)

    def test_invalid_request_echoes_usable_ids(self):
        base = b'{"jsonrpc":"2.0","method":0,"id":'
        big = b'-' + b'9' * 4000
        ident = 'snowman \u2603, quote " \\ \n'
        zero, number, string = self.raw(base + b'-0}', base + big + b'}',
                                        request(0, ident))
        self.assertIn(b'"id":-0,', zero)
        self.assert_error(json.loads(zero), -32600, 0)
        self.assertIn(b'"id":' + big + b',', number)
        self.assert_error(json.loads(number), -32600, int(big))
        self.assert_error(json.loads(string), -32600, ident)

    def test_exact_input_bound_does_not_change_session(self):
        frame = json.dumps(initialize()).encode().ljust(4096)
        replies = self.send(frame + b' ', READY[1], request('tools/list', 7),
                            frame, READY[1], request('ping', 8))
        self.assertEqual(replies[0], b'L')
        self.assertEqual(replies[1], b'')
        self.assert_error(replies[2], -32002, 7)
        self.assertEqual(replies[3]['result']['protocolVersion'], PIN)
        self.assertEqual(replies[4], b'')
        self.assertEqual(replies[5]['id'], 8)

    def test_row_escaping_survives_both_json_encodings(self):
        value = 'non-ASCII \U0001f680 " \\ \n\r\t\x01'
        self.env['MCP_TEST_ROW'] = value
        _, _, response = self.send(*READY, call())
        self.assert_rows(response, [
            {'name': 'fixture', 'version': value, 'selection': 'retained'},
        ])

    def test_encoded_reply_cap_includes_id_text_and_final_lf(self):
        self.env['MCP_TEST_ROW'] = ''
        _, _, empty = self.raw(*READY, call(''))
        padding = 24 * 1024 - len(empty) - 1  # Driver strips LF.
        ident = 'i' * (padding % 2)  # Each row byte below adds two bytes.
        version = 'v' * (padding // 2)
        self.env['MCP_TEST_ROW'] = version
        _, _, boundary, rejected, ping = self.raw(
            *READY, call(ident), call(ident + 'x'), request('ping', 9))
        self.assertEqual(len(boundary) + 1, 24 * 1024)
        self.assert_rows(json.loads(boundary), [
            {'name': 'fixture', 'version': version, 'selection': 'retained'},
        ])
        self.assert_tool_error(json.loads(rejected), ident + 'x')
        self.assertEqual(json.loads(ping)['result'], {})

    def test_allocation_failures_do_not_consume_initialize(self):
        for fault in ('MCP_TEST_FAIL_PARSE', 'MCP_TEST_FAIL_REPLY'):
            with self.subTest(fault=fault):
                self.env[fault] = '1'
                faulted, silence, early, init, _, discovery = self.send(
                    initialize(), READY[1], request('tools/list', 3),
                    initialize(ident=4), READY[1], request('tools/list', 5))
                del self.env[fault]
                if fault == 'MCP_TEST_FAIL_PARSE':
                    self.assert_error(faulted, -32603)
                else:
                    self.assertEqual(faulted, b'E')
                self.assertEqual(silence, b'')
                self.assert_error(early, -32002, 3)
                self.assertEqual(init['result']['protocolVersion'], PIN)
                self.assertEqual(discovery['result']['tools'][0]['name'],
                                 'pkg_list')


if __name__ == '__main__':
    unittest.main()
