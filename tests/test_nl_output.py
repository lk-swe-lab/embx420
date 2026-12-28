"""Check @ result bytes with real terminal descriptors and offline replies."""
import contextlib
import errno
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import tempfile
import termios
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]


class OutputTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.base = Path(cls.temp.name)
        source = cls.base / 'driver.c'
        source.write_text(r'''
#include "host_nl.h"
#include "host_mcp_transport.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *file;
static int code;
size_t __real_fwrite(const void *, size_t, size_t, FILE *);
size_t __wrap_fwrite(const void *p, size_t s, size_t n, FILE *f) {
    if (getenv("AISHELL_OUTPUT_FAULT") && f == stdout) return 0;
    return __real_fwrite(p, s, n, f);
}
int host_mcp_local_catalog(host_mcp_reply *r) {
    r->data = strdup("{}"); r->size = 2; return 0;
}
int host_mcp_local_proposal(const char *p,
    int (*confirm)(const char *, const char *), host_mcp_reply *r) {
    if (confirm(p, "Offline fixture") != 1) return 0;
    FILE *f = fopen(file, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END); r->size = (size_t)ftell(f); rewind(f);
    r->data = malloc(r->size + 1);
    if (fread(r->data, 1, r->size, f) != r->size) abort();
    fclose(f); return code;
}
int main(int argc, char **argv) {
    if (argc != 3) return 99;
    file = argv[1]; code = atoi(argv[2]);
    int status = 7;
    int rc = host_nl_input("offline", &status);
    fprintf(stderr, "fixture rc=%d status=%d\n", rc, status);
    return rc < 0 ? 9 : status;
}
''')
        cls.driver = cls.base / 'driver'
        flags = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                 '-no-pie'] if 'ASAN_OPTIONS' in os.environ else []
        subprocess.run(['cc', '-D_GNU_SOURCE', '-std=c17', '-Wall', '-Wextra',
                        '-ffunction-sections', '-fdata-sections',
                        '-Wl,--gc-sections', '-Wl,--wrap=fwrite', '-Isrc', *flags, str(source),
                        'src/host_nl.c', 'src/shell_input.c', 'src/pkg_json.c',
                        '-o', str(cls.driver)], cwd=ROOT, check=True,
                       capture_output=True)
        cls.helper = cls.base / 'helper'
        cls.helper.write_text('#!/usr/bin/python3\nprint(\'{"name":"fixture","arguments":{}}\')\n')
        cls.helper.chmod(0o700)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_reply(self, data, terminal_in=True, terminal_out=True, code=1,
                  full=False, fault=False):
        reply = self.base / 'reply'
        reply.write_bytes(data)
        master, slave = pty.openpty()
        attrs = termios.tcgetattr(slave)
        attrs[0] = attrs[0] & ~termios.ICRNL
        attrs[1] = attrs[1] & ~termios.OPOST
        attrs[3] = attrs[3] & ~termios.ECHO
        termios.tcsetattr(slave, termios.TCSANOW, attrs)
        env = dict(os.environ, HOME=str(self.base), BNF_NL_HELPER=str(self.helper))
        if fault:
            env['AISHELL_OUTPUT_FAULT'] = '1'
        target = open('/dev/full', 'wb') if full else None
        try:
            with subprocess.Popen([str(self.driver), str(reply), str(code)],
                                  stdin=slave if terminal_in else subprocess.PIPE,
                                  stdout=target if full else (slave if terminal_out else subprocess.PIPE),
                                  stderr=subprocess.PIPE, env=env) as child:
                os.close(slave)
                slave = None
                if terminal_in:
                    os.write(master, b'yes\n')
                else:
                    child.stdin.write(b'yes\n')
                    child.stdin.close()
                out = bytearray()
                if terminal_out and not full:
                    deadline = time.monotonic() + 5
                    while True:
                        self.assertLess(time.monotonic(), deadline)
                        if not select.select([master], [], [], .1)[0]:
                            continue
                        try:
                            chunk = os.read(master, 65536)
                        except OSError as e:
                            if e.errno == errno.EIO:
                                break
                            raise
                        if not chunk:
                            break
                        out.extend(chunk)
                elif not full:
                    out.extend(child.stdout.read())
                err = child.stderr.read()
                rc = child.wait(timeout=5)
                return rc, bytes(out), err
        finally:
            if slave is not None:
                os.close(slave)
            os.close(master)
            if target:
                target.close()

    def test_text_is_readable_only_with_both_terminals(self):
        data = b'{"result":{"content":[{"type":"text","text":"Hello, Offline!\\n"}]}}\n'
        rc, out, err = self.run_reply(data)
        self.assertEqual((rc, out), (0, b'Hello, Offline!\n'), err)
        for tin, tout in [(False, False), (True, False), (False, True)]:
            rc, out, err = self.run_reply(data, tin, tout)
            self.assertEqual((rc, out), (0, data), err)
    def test_structured_json_replaces_duplicate_text(self):
        value = {'rows': [{'name': 'one', 'n': 2}], 'ok': True,
                 'empty': [], 'none': None, 'unicode': '\u202e\u00e9\U0001f600',
                 'controls': '\x1b\n\t\r"\\'}
        data = json.dumps({'result': {'structuredContent': value,
                           'content': [{'type': 'text', 'text': json.dumps(value)}]}}).encode()
        rc, out, err = self.run_reply(data)
        self.assertEqual(rc, 0, err)
        self.assertEqual(out, (json.dumps(value, indent=2, ensure_ascii=True,
                                         separators=(',', ': ')) + '\n').encode())
        self.assertEqual(json.loads(out), value)

    def test_errors_are_readable_and_keep_dispatch_status(self):
        for payload, expected in [
            ({'result': {'isError': True, 'content': [
                {'type': 'text', 'text': 'Cannot read.'}],
                'structuredContent': {'status': 1}}}, b'Error: Cannot read.\n'),
            ({'error': {'code': -7, 'message': 'No route.'}},
             b'Error: No route.\n')]:
            rc, out, err = self.run_reply(json.dumps(payload).encode(), code=2)
            self.assertEqual((rc, out), (1, expected), err)
            self.assertIn(b'fixture rc=0 status=1\n', err)

    def test_controls_are_escaped_and_text_is_not_run(self):
        text = ''.join(chr(c) for c in range(1, 32)) + '\x7f\u009b\u202e; touch NEVER'
        data = json.dumps({'result': {'content': [
            {'type': 'text', 'text': text}, {'type': 'text', 'text': 'next'}]}}).encode()
        safe = b''.join(bytes([c]) if 32 <= c <= 126 or c == 10 else
                        f'\\x{c:02x}'.encode() for c in text.encode())
        rc, out, err = self.run_reply(data)
        self.assertEqual((rc, out), (0, safe + b'\nnext\n'), err)
        self.assertFalse((self.base / 'NEVER').exists())

    def test_invalid_reply_is_bounded_safe_fallback(self):
        for data in (b'bad\x1b\xff\0', b'[' * 100000,
                     b'{"result":{"content":[]}}',
                     b'{"result":{"content":[{"type":"image","text":"not text"}]}}',
                     b'{"result":{"content":[{"type":"text","text":"a\\u0000b"}]}}'):
            rc, out, err = self.run_reply(data)
            self.assertEqual(rc, 0, err)
            self.assertTrue(out.startswith(b'@ result: cannot format reply\n'), out)
            self.assertLessEqual(len(out), 8192)
            self.assertNotIn(b'\x1b', out)
            self.assertNotIn(b'\xff', out)
            self.assertNotIn(b'\0', out)
            rc, out, err = self.run_reply(data, False, False)
            self.assertEqual((rc, out), (0, data), err)

    def test_long_text_is_bounded_and_marked(self):
        data = json.dumps({'result': {'content': [
            {'type': 'text', 'text': '\x1b' * 30000}]}}).encode()
        rc, out, err = self.run_reply(data)
        self.assertEqual(rc, 0, err)
        self.assertLessEqual(len(out), 65580)
        self.assertIn(b'@ result: display limit\n', out)
        self.assertNotIn(b'\x1b', out)

    def test_file_output_keeps_exact_reply_bytes(self):
        data = b'{ "result": {"content": [{"type":"text","text":"a\\\\nb"}]}}\n'
        reply = self.base / 'file-reply'
        reply.write_bytes(data)
        target = self.base / 'captured'
        with target.open('wb') as stream:
            result = subprocess.run([str(self.driver), str(reply), '1'],
                                    input=b'yes\n', stdout=stream,
                                    stderr=subprocess.PIPE, timeout=5,
                                    env=dict(os.environ, HOME=str(self.base),
                                             BNF_NL_HELPER=str(self.helper)))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(target.read_bytes(), data)

    def test_terminal_short_write_is_not_success(self):
        data = b'{"result":{"content":[{"type":"text","text":"ok"}]}}'
        rc, out, err = self.run_reply(data, fault=True)
        self.assertEqual(rc, 9, err)
        self.assertIn(b'fixture rc=-1 status=0\n', err)

    def test_stdout_failure_is_not_success(self):
        data = b'{"result":{"content":[{"type":"text","text":"ok"}]}}'
        rc, out, err = self.run_reply(data, full=True, terminal_out=False)
        self.assertEqual(rc, 9, err)
        self.assertIn(b'fixture rc=-1 status=0\n', err)


class ShellOutputTests(unittest.TestCase):
    def test_real_shell_terminal_result_and_ordinary_bytes(self):
        catalog = Path(os.environ.get('AISHELL_TEST_CATALOG',
                                      ROOT / 'build/catalog-0.4.28/catalog.json'))
        program = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell'))
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            helper = home / 'helper'
            helper.write_text('#!/usr/bin/python3\nprint(\'{"name":"hello","arguments":{"name":"Offline"}}\')\n')
            helper.chmod(0o700)
            master, slave = pty.openpty()
            attrs = termios.tcgetattr(slave)
            attrs[1] &= ~termios.OPOST
            attrs[3] &= ~termios.ECHO
            termios.tcsetattr(slave, termios.TCSANOW, attrs)
            env = dict(os.environ, HOME=tmp, BNF_NL_HELPER=str(helper))
            try:
                with subprocess.Popen([str(program), '--no-mcp', '--catalog',
                                       str(catalog), '--load', 'hello',
                                       '--external', 'print=/usr/bin/printf'],
                                      cwd=home, env=env, stdin=slave,
                                      stdout=slave, stderr=subprocess.PIPE) as child, \
                        contextlib.ExitStack() as cleanup:
                    cleanup.callback(lambda: child.kill() if child.poll() is None else None)
                    os.close(slave)
                    slave = None
                    def until(marker):
                        out, err = bytearray(), bytearray()
                        deadline = time.monotonic() + 5
                        while marker not in err:
                            ready, _, _ = select.select([master, child.stderr], [], [],
                                                        max(0, deadline - time.monotonic()))
                            self.assertTrue(ready, (out, err))
                            for fd in ready:
                                chunk = os.read(fd if isinstance(fd, int) else fd.fileno(), 65536)
                                self.assertTrue(chunk, (out, err))
                                (out if fd == master else err).extend(chunk)
                        while select.select([master], [], [], 0)[0]:
                            out.extend(os.read(master, 65536))
                        return bytes(out), bytes(err)
                    initial, err = until(b'$ ')
                    self.assertIn(b'Available packages:', initial)
                    os.write(master, b'@ greet\n')
                    out, err = until(b'Type yes to run: ')
                    self.assertEqual(out, b'')
                    self.assertIn(b'{"name":"hello","arguments":{"name":"Offline"}}\n', err)
                    os.write(master, b'yes\n')
                    out, err = until(b'$ ')
                    self.assertEqual(out, b'Hello, Offline!\n')
                    self.assertIn(b'@ execution status: 0\n', err)
                    os.write(master, b'print "\\\\033[2Jordinary\\\\377"\n')
                    out, err = until(b'$ ')
                    self.assertEqual(out, b'\x1b[2Jordinary\xff')
                    os.write(master, b'exit\n')
                    self.assertEqual(child.wait(timeout=5), 0)
            finally:
                os.close(master)
                if slave is not None:
                    os.close(slave)


if __name__ == '__main__':
    unittest.main()
