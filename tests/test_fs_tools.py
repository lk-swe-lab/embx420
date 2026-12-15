"""Summary: Exercise typed filesystem tools on a real private MCP host.
Purpose: Prove package routing and workspace boundaries without shell fallback.
"""
import contextlib
import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest
from test_remote_admin_local import Peer, PROGRAM, CATALOG


class FilesystemTools(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='fs-')
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.home = self.base / 'h'
        self.home.mkdir(mode=0o700)
        self.work = self.base / 'w'
        self.work.mkdir(mode=0o700)
        self.env = {'HOME': str(self.home), 'PATH': '/nonexistent',
                    'TMPDIR': str(self.base), 'LC_ALL': 'C'}
        for key in ('ASAN_OPTIONS', 'UBSAN_OPTIONS'):
            if key in os.environ:
                self.env[key] = os.environ[key]

    @contextlib.contextmanager
    def host(self, names=('pwd',), workspace=True, writable=False,
             startup=False, program=None):
        run = self.base / ('r' + str(time.monotonic_ns()))
        run.mkdir(mode=0o700)
        token = run / 'server.token'
        token.write_bytes(os.urandom(32))
        token.chmod(0o600)
        args = [str(program or PROGRAM), '--no-mcp', '--catalog', str(CATALOG)]
        for name in names:
            args += ['--load', name]
        if startup:
            args += ['--mcp-start-files', str(run), str(self.work)]
        process = subprocess.Popen(args, env=self.env, cwd=self.base,
                                   stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE)
        peer = None
        self.early_stderr = b''
        try:
            suffix = ' ' + str(self.work) if workspace else ''
            if not startup:
                start = 'start-files' if writable else 'start'
                process.stdin.write(f'mcp {start} {run}{suffix}\n'.encode())
                process.stdin.flush()
            deadline = time.monotonic() + 5
            while not (run / 'mcp.sock').exists():
                if process.poll() is not None or time.monotonic() > deadline:
                    self.fail('private MCP did not start')
                time.sleep(0.005)
            peer = Peer(process, run)
            yield peer
        finally:
            if peer:
                peer.close()
            process.stdin.close()
            process.stdin = None
            try:
                out, err = process.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                out, err = process.communicate()
                self.fail(f'host blocked: {out!r} {err!r}')
            err = self.early_stderr + err
            self.last_stdout = out
            self.assertEqual(process.returncode, 0, (out, err))
            self.assertNotIn(b'ERROR: AddressSanitizer', err)
            self.assertNotIn(b'runtime error:', err)
            self.assertFalse((run / 'mcp.sock').exists())

    def result(self, peer, name, args):
        reply = peer.call(name, args)
        self.assertNotIn('error', reply, reply)
        self.assertFalse(reply['result'].get('isError', False), reply)
        return reply['result']['structuredContent']

    def test_filesystem_catalog_has_closed_result_schemas(self):
        expected = {
            'pwd': {'path', 'scope'}, 'list_files': {'rows'},
            'cat': {'encoding', 'data', 'bytes'},
            'head': {'encoding', 'data', 'bytes'},
            'tail': {'encoding', 'data', 'bytes'},
            'stat': {'type', 'size', 'mode', 'mtime'},
            'mkdir': {'status', 'committed'},
            'touch': {'status', 'committed'},
            'cp': {'status', 'committed'}, 'mv': {'status', 'committed'}}
        with self.host(('pwd', 'ls', 'cat', 'head', 'tail', 'stat',
                        'mkdir', 'touch', 'cp', 'mv'), writable=True) as peer:
            tools = peer.rpc('tools/list', {})['result']['tools']
            for tool in tools:
                if tool['name'] not in expected:
                    continue
                schema = tool.get('outputSchema')
                self.assertIsNotNone(schema, tool['name'])
                self.assertEqual(schema['type'], 'object')
                self.assertFalse(schema['additionalProperties'])
                self.assertEqual(set(schema['required']),
                                 expected[tool['name']])
                self.assertEqual(set(schema['properties']),
                                 expected[tool['name']])

    def test_read_byte_limit_and_line_defaults(self):
        import base64
        data = self.work / 'data'
        data.write_bytes(b'\xff' * 4096)
        with self.host(('cat', 'head', 'tail')) as peer:
            value = self.result(peer, 'cat', {'path': 'data'})
            self.assertEqual(base64.b64decode(value['data']), b'\xff' * 4096)
            data.write_bytes(b'x' * 4097)
            reply = peer.call('cat', {'path': 'data'})
            self.assertTrue(reply['result']['isError'], reply)
            chunks = [f'line-{i}\n'.encode() for i in range(12)]
            data.write_bytes(b''.join(chunks))
            for name, expected in (('head', b''.join(chunks[:10])),
                                   ('tail', b''.join(chunks[-10:]))):
                value = self.result(peer, name, {'path': 'data'})
                self.assertEqual(base64.b64decode(value['data']), expected)
            data.write_bytes(b'')
            value = self.result(peer, 'cat', {'path': 'data'})
            self.assertEqual(value, {'encoding': 'base64', 'data': '',
                                     'bytes': 0})

    def test_hidden_directory_entries_spend_the_scan_budget(self):
        for i in range(257):
            (self.work / f'.hidden-{i}').touch()
        with self.host(('ls',)) as peer:
            reply = peer.call('list_files', {})
            self.assertTrue(reply['result']['isError'], reply)
            self.assertNotIn('structuredContent', reply['result'])
            self.assertIn('work limit', str(reply))

    def test_literal_paths_and_no_generic_execution_route(self):
        with self.host(('touch', 'cp'), writable=True) as peer:
            literal = 'literal;$(id)'
            self.result(peer, 'touch', {'path': literal})
            self.assertTrue((self.work / literal).is_file())
            for name in ('run_command', 'shell', 'exec', 'ls'):
                self.assertIn('error', peer.call(name, {
                    'command': 'touch ../must-not-exist'}))
            self.assertFalse((self.base / 'must-not-exist').exists())
            reply = peer.call('cp', {'path': literal,
                                     'destination': 'copy', 'force': True})
            self.assertTrue(reply['result']['isError'], reply)
            self.assertFalse((self.work / 'copy').exists())

    def test_missing_secure_open_never_falls_back(self):
        root = Path(__file__).resolve().parents[1]
        fault = os.environ.get('AISHELL_FS_OPEN_FAULT_PROGRAM',
                               str(root / 'build/aishell-fs-open-fault'))
        self.env['FS_NO_SECURE_OPEN'] = '1'
        (self.work / 'data').write_bytes(b'cannot-read-without-secure-open')
        with self.host(('ls', 'cat', 'stat'), program=fault) as peer:
            for name, path in (('list_files', '.'), ('cat', 'data'),
                               ('stat', 'data')):
                reply = peer.call(name, {'path': path})
                self.assertTrue(reply['result'].get('isError'),
                                'secure open unavailable but got ' + str(reply))

    def test_write_listener_rejects_implicit_or_nonprivate_workspace(self):
        run = self.base / 'policy-run'
        run.mkdir(mode=0o700)
        token = run / 'server.token'
        token.write_bytes(os.urandom(32))
        token.chmod(0o600)
        self.work.chmod(0o755)
        command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG),
                   '--load', 'touch']
        result = subprocess.run(command + ['--mcp-start-files', str(run),
                                           str(self.work)], env=self.env,
                                input=b'', capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 1, result)
        self.assertFalse((run / 'mcp.sock').exists())
        result = subprocess.run(command, env=self.env,
                                input=f'mcp start-files {run}\n'.encode(),
                                capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 2, result)
        self.assertFalse((run / 'mcp.sock').exists())
        self.assertEqual(list(self.work.iterdir()), [])
        self.work.chmod(0o700)

    def test_explicit_write_startup_flag(self):
        help_result = subprocess.run([str(PROGRAM), '--help'], env=self.env,
                                     capture_output=True, timeout=5)
        self.assertIn(b'--mcp-start-files RUN WORKSPACE', help_result.stdout)
        with self.host(('touch',), writable=True, startup=True) as peer:
            self.assertIn('touch', peer.names())
            self.result(peer, 'touch', {'path': 'new'})
            peer.host.stdin.write(b'mcp status\n')
            peer.host.stdin.flush()
        self.assertEqual(self.last_stdout, b'mcp: on (workspace files)\n')
        self.assertTrue((self.work / 'new').exists())
        for args in (['--mcp-start-files'], ['--mcp-start-files', 'r'],
                     ['--mcp-start-files', 'r', 'w', '--available-json']):
            result = subprocess.run([str(PROGRAM), *args], env=self.env,
                                    capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 2, result)

    def test_special_resources_never_block_or_modify_outside(self):
        outside = self.base / 'private'
        outside.write_bytes(b'private')
        (self.work / 'link').symlink_to(outside)
        (self.work / 'escape').symlink_to(self.base)
        os.link(outside, self.work / 'hard')
        os.mkfifo(self.work / 'fifo')
        before = outside.stat()
        with self.host(('cat', 'head', 'tail', 'stat', 'cp', 'mv',
                        'mkdir', 'touch'), writable=True) as peer:
            parent_before = self.base.stat()
            link_before = (self.work / 'link').lstat()
            for name in ('cat', 'head', 'tail', 'cp', 'mv'):
                for path in ('fifo', 'link', 'hard', 'escape/private'):
                    args = {'path': path}
                    if name in ('cp', 'mv'):
                        args['destination'] = 'must-not-exist'
                    started = time.monotonic()
                    reply = peer.call(name, args)
                    self.assertLess(time.monotonic() - started, 2)
                    self.assertTrue(reply.get('error') or
                                    reply['result'].get('isError'), reply)
                    self.assertFalse((self.work / 'must-not-exist').exists())
            for name in ('mkdir', 'touch'):
                for path in ('fifo', 'link', 'hard', 'escape/private'):
                    reply = peer.call(name, {'path': path})
                    self.assertTrue(reply.get('error') or
                                    reply['result'].get('isError'), reply)
            reply = peer.call('stat', {'path': 'fifo'})
            self.assertTrue(reply['result']['isError'], reply)
            parent_after = self.base.stat()
            self.assertEqual(parent_after.st_mtime_ns,
                             parent_before.st_mtime_ns)
            self.assertEqual(parent_after.st_ctime_ns,
                             parent_before.st_ctime_ns)
            link_after = (self.work / 'link').lstat()
            self.assertEqual(link_after.st_mtime_ns, link_before.st_mtime_ns)
            self.assertEqual(link_after.st_ino, link_before.st_ino)
        self.assertEqual(outside.read_bytes(), b'private')
        after = outside.stat()
        self.assertEqual(after.st_mtime_ns, before.st_mtime_ns)
        self.assertEqual(after.st_ctime_ns, before.st_ctime_ns)
        self.assertEqual(after.st_nlink, before.st_nlink)

    def test_local_catalog_and_confirmation_use_live_schemas(self):
        import json
        root = Path(__file__).resolve().parents[1]
        for writable, answer in ((False, 'no'), (True, 'no'), (True, 'yes')):
            tag = str(writable) + answer
            capture = self.base / ('catalog-' + tag)
            helper = self.base / ('helper-' + tag)
            helper.write_text(
                '#!/usr/bin/python3 -I\n'
                'import json, sys\nfrom pathlib import Path\n'
                f'sys.path.insert(0, {str(root / "scripts")!r})\n'
                'import codex_helper as helper\n'
                '_, catalog = helper.inputs(sys.argv[1:], sys.stdin)\n'
                'names = {t["name"] for t in catalog["tools"]}\n'
                'proposal = ({"name":"touch","arguments":{"path":'
                '"approved"}} if "touch" in names else '
                '{"name":"pwd","arguments":{}})\n'
                'line = helper.validate(proposal, catalog)\n'
                f'Path({str(capture)!r}).write_text(json.dumps(catalog))\n'
                'print(line)\n')
            helper.chmod(0o700)
            self.env['BNF_NL_HELPER'] = str(helper)
            with self.host(('pwd', 'cat', 'head', 'tail', 'stat', 'ls',
                            'touch', 'mkdir', 'cp', 'mv'),
                           writable=writable) as peer:
                ordinary_names = peer.names()
                peer.host.stdin.write(b'@ local catalog test\n')
                peer.host.stdin.flush()
                deadline = time.monotonic() + 3
                while not capture.exists() and time.monotonic() < deadline:
                    time.sleep(0.005)
                self.assertTrue(capture.exists(),
                                'helper rejected the live typed catalog')
                local = json.loads(capture.read_bytes())
                self.assertEqual({t['name'] for t in local['tools']},
                                 ordinary_names)
                import select
                prompt = b'Type yes to run:'
                shown = b''
                deadline = time.monotonic() + 3
                while prompt not in shown:
                    ready, _, _ = select.select(
                        [peer.host.stderr], [], [],
                        max(0, deadline - time.monotonic()))
                    self.assertTrue(ready, shown)
                    chunk = os.read(peer.host.stderr.fileno(), 4096)
                    self.assertTrue(chunk, shown)
                    shown += chunk
                    self.early_stderr += chunk
                self.assertFalse((self.work / 'approved').exists())
                peer.host.stdin.write(answer.encode() + b'\n')
                peer.host.stdin.flush()
                if writable and answer == 'yes':
                    deadline = time.monotonic() + 3
                    while not (self.work / 'approved').exists():
                        self.assertLess(time.monotonic(), deadline)
                        time.sleep(0.005)
                else:
                    self.assertEqual(peer.names(), ordinary_names)
                    self.assertFalse((self.work / 'approved').exists())

    def test_old_host_prefix_and_exact_export_inventory(self):
        import json
        root = Path(__file__).resolve().parents[1]
        selected = {'pwd', 'ls', 'cat', 'head', 'tail', 'stat', 'mkdir',
                    'touch', 'cp', 'mv', 'hello'}
        paths = []
        for row in json.loads(CATALOG.read_bytes())['packages']:
            name = row['name']
            if name not in selected:
                continue
            path = CATALOG.parent / row['path'] / 'lib' / (name + '.so')
            paths.append(str(path))
            symbols = subprocess.run(
                ['/usr/bin/nm', '-D', '--defined-only', str(path)],
                capture_output=True, timeout=5, check=True).stdout.splitlines()
            exports = {line.split()[-1].decode() for line in symbols}
            expected = {'aishell_module_entry_v1'}
            if name == 'ls':
                expected.add('aishell_list_files_entry_v1')
            elif name == 'hello':
                expected.add('aishell_text_tool_entry_v1')
            else:
                expected.add('aishell_fs_tool_entry_v1')
            if name == 'cat':
                expected.add('aishell_execution_entry_v1')
            self.assertEqual(exports, expected, name)
        guard = os.environ.get('AISHELL_FS_GUARD_PROGRAM',
                               str(root / 'build/fs-abi-guard'))
        result = subprocess.run([guard, *paths],
                                capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_cli_source_build_needs_no_new_typed_service(self):
        root = Path(__file__).resolve().parents[1]
        for name in ('pwd', 'cat', 'head', 'tail', 'stat',
                     'mkdir', 'touch', 'cp', 'mv'):
            command = ['/usr/bin/gcc-13', '-std=c17', '-shared', '-fPIC',
                       '-Wl,-z,defs', '-Isrc',
                       '-Ibuild/module-deps/argtable3/include',
                       'src/cmd_' + name + '.c', 'src/cmd_lines.c',
                       'src/cmd_metadata.c',
                       '-Lbuild/module-deps/argtable3/lib', '-largtable3',
                       '-lm', '-o', str(self.base / (name + '.so'))]
            result = subprocess.run(command, cwd=root, capture_output=True,
                                    timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_all_ten_are_real_loaded_routes_and_policy_is_explicit(self):
        names = ('pwd', 'ls', 'cat', 'head', 'tail', 'stat', 'mkdir',
                 'touch', 'cp', 'mv')
        writes = {'mkdir', 'touch', 'cp', 'mv'}
        expected = set(names) - {'ls'} | {'list_files'}
        with self.host((*names, 'pkg'), writable=True) as peer:
            self.assertEqual(peer.names(), expected | {'pkg_list'})
            tools = peer.rpc('tools/list', {})['result']['tools']
            for tool in tools:
                if tool['name'] in expected - {'list_files'}:
                    self.assertFalse(tool['inputSchema'][
                        'additionalProperties'])
                    self.assertEqual(tool['annotations']['readOnlyHint'],
                                     tool['name'] not in writes)
                    if tool['name'] in writes:
                        self.assertEqual(
                            tool['annotations']['destructiveHint'],
                            tool['name'] == 'mv')
            peer.host.stdin.write(b'pkg remove cat\n')
            peer.host.stdin.flush()
            deadline = time.monotonic() + 3
            while 'cat' in peer.names() and time.monotonic() < deadline:
                time.sleep(0.005)
            self.assertNotIn('cat', peer.names())
            self.assertIn('error', peer.call('cat', {'path': 'missing'}))
        with self.host(names) as peer:
            self.assertEqual(peer.names(), expected - writes | {'pkg_list'})
            for name in writes:
                args = {'path': 'x', 'destination': 'y'}
                self.assertIn('error', peer.call(name, args))
        with self.host(names, workspace=False) as peer:
            self.assertEqual(peer.names(), {'pkg_list'})
        with self.host((), writable=True) as peer:
            self.assertEqual(peer.names(), {'pkg_list'})

    def test_ls_matches_native_provider_and_rejects_escape(self):
        (self.work / 'a').write_bytes(b'a')
        (self.work / 'nested').mkdir()
        (self.work / '.hidden').write_bytes(b'h')
        (self.work / 'escape').symlink_to(self.base)
        args = [str(PROGRAM), '--catalog', str(CATALOG), '--load', 'ls',
                'ls', '--json', str(self.work)]
        native = subprocess.run(args, env=self.env, capture_output=True,
                                timeout=5, check=True)
        import json
        native_value = json.loads(native.stdout)
        with self.host(('ls',)) as peer:
            value = self.result(peer, 'list_files', {'path': '.'})
            self.assertEqual({row['name'] for row in value['rows']},
                             {'a', 'nested', 'escape'})
            self.assertEqual(value['rows'], native_value)
            for path in ('..', '../h', 'escape', '/etc'):
                reply = peer.call('list_files', {'path': path})
                self.assertTrue(reply.get('error') or
                                reply['result'].get('isError'), reply)

    def test_pinned_workspace_survives_name_replacement(self):
        (self.work / 'data').write_bytes(b'original')
        outside = self.base / 'outside'
        outside.mkdir()
        (outside / 'data').write_bytes(b'private')
        with self.host(('cat', 'touch'), writable=True) as peer:
            self.work.rename(self.base / 'old-work')
            self.work.symlink_to(outside)
            import base64
            value = self.result(peer, 'cat', {'path': 'data'})
            self.assertEqual(base64.b64decode(value['data']), b'original')
            self.result(peer, 'touch', {'path': 'created'})
            self.assertTrue((self.base / 'old-work/created').exists())
            self.assertFalse((outside / 'created').exists())
            self.assertEqual((outside / 'data').read_bytes(), b'private')

    def test_mv_renames_without_replace_or_copy_fallback(self):
        source = self.work / 'source'
        source.write_bytes(b'payload')
        inode = source.stat().st_ino
        (self.work / 'exists').write_bytes(b'keep')
        with self.host(('mv',), writable=True) as peer:
            self.assertIn('mv', peer.names(), 'typed mv provider missing')
            reply = peer.call('mv', {'path': 'source',
                                     'destination': 'exists'})
            self.assertTrue(reply['result']['isError'], reply)
            self.assertTrue(source.exists())
            self.assertEqual((self.work / 'exists').read_bytes(), b'keep')
            value = self.result(peer, 'mv', {'path': 'source',
                                             'destination': 'moved'})
            self.assertEqual(value, {'status': 'ok', 'committed': True})
            self.assertFalse(source.exists())
            self.assertEqual((self.work / 'moved').stat().st_ino, inode)
            self.assertEqual((self.work / 'moved').read_bytes(), b'payload')
            (self.work / 'dir').mkdir()
            reply = peer.call('mv', {'path': 'dir', 'destination': 'other'})
            self.assertTrue(reply['result']['isError'], reply)
            self.assertTrue((self.work / 'dir').is_dir())

    def test_cp_binary_copy_refuses_existing_destination(self):
        data = bytes(range(256))
        source = self.work / 'source'
        source.write_bytes(data)
        source.chmod(0o640)
        (self.work / 'exists').write_bytes(b'keep')
        with self.host(('cp',), writable=True) as peer:
            self.assertIn('cp', peer.names(), 'typed cp provider missing')
            value = self.result(peer, 'cp', {'path': 'source',
                                             'destination': 'copy'})
            self.assertEqual(value, {'status': 'ok', 'committed': True})
            self.assertEqual((self.work / 'copy').read_bytes(), data)
            self.assertEqual((self.work / 'copy').stat().st_mode & 0o777,
                             0o640)
            for dest in ('exists', '../outside', 'copy/nested', 'source'):
                reply = peer.call('cp', {'path': 'source',
                                         'destination': dest})
                self.assertTrue(reply.get('error') or
                                reply['result'].get('isError'), reply)
            self.assertEqual((self.work / 'exists').read_bytes(), b'keep')
            self.assertEqual(source.read_bytes(), data)

    def test_touch_creates_only_absent_file_and_preserves_existing(self):
        outside = self.base / 'outside'
        outside.write_bytes(b'private')
        os.link(outside, self.work / 'hard')
        (self.work / 'link').symlink_to(outside)
        with self.host(('touch',), writable=True) as peer:
            self.assertIn('touch', peer.names(), 'typed touch provider missing')
            self.assertEqual(self.result(peer, 'touch', {'path': 'new'}),
                             {'status': 'ok', 'committed': True})
            self.assertEqual((self.work / 'new').read_bytes(), b'')
            before = outside.stat()
            for path in ('new', 'hard', 'link'):
                reply = peer.call('touch', {'path': path})
                self.assertTrue(reply['result']['isError'], reply)
                self.assertFalse(reply['result']['structuredContent'][
                    'committed'], reply)
            self.assertEqual(outside.stat().st_mtime_ns, before.st_mtime_ns)
            self.assertEqual(outside.stat().st_ctime_ns, before.st_ctime_ns)

    def test_mkdir_requires_write_listener_and_never_replaces(self):
        with self.host(('mkdir',)) as peer:
            self.assertNotIn('mkdir', peer.names())
            self.assertIn('error', peer.call('mkdir', {'path': 'new'}))
            self.assertFalse((self.work / 'new').exists())
        with self.host(('mkdir',), writable=True) as peer:
            self.assertIn('mkdir', peer.names())
            result = self.result(peer, 'mkdir', {'path': 'new'})
            self.assertEqual(result, {'status': 'ok', 'committed': True})
            self.assertTrue((self.work / 'new').is_dir())
            for path in ('new', '../escape', '/escape', 'new/nested', '.'):
                reply = peer.call('mkdir', {'path': path})
                self.assertTrue(reply.get('error') or
                                reply['result'].get('isError'), reply)
            self.assertFalse((self.base / 'escape').exists())

    def test_stat_reads_pinned_metadata_without_following_links(self):
        (self.work / 'data').write_bytes(b'abc')
        (self.work / 'link').symlink_to(self.base / 'private')
        with self.host(('stat',)) as peer:
            self.assertIn('stat', peer.names(),
                          'typed stat provider is missing')
            value = self.result(peer, 'stat', {'path': 'data'})
            self.assertEqual(value['size'], 3)
            self.assertEqual(value['type'], 'regular file')
            self.assertEqual(self.result(peer, 'stat', {'path': 'link'})[
                'type'], 'symbolic link')
            self.assertEqual(self.result(peer, 'stat', {'path': '.'})[
                'type'], 'directory')
            reply = peer.call('stat', {'path': 'link/child'})
            self.assertTrue(reply.get('error') or
                            reply['result'].get('isError'), reply)

    def test_tail_returns_exact_last_lines(self):
        import base64
        data = b'a\n\x00\xff\nb\nlast'
        (self.work / 'data').write_bytes(data)
        with self.host(('tail',)) as peer:
            self.assertIn('tail', peer.names(),
                          'typed tail provider is missing')
            for count, expected in ((0, b''), (1, b'last'),
                                    (2, b'b\nlast'), (256, data)):
                result = self.result(peer, 'tail', {'path': 'data',
                                                    'lines': count})
                self.assertEqual(base64.b64decode(result['data']), expected)
            (self.work / 'data').write_bytes(b'a\nb\n')
            result = self.result(peer, 'tail', {'path': 'data', 'lines': 1})
            self.assertEqual(base64.b64decode(result['data']), b'b\n')

    def test_head_returns_exact_first_lines(self):
        import base64
        data = b'a\n\x00\xff\nb\nlast'
        (self.work / 'data').write_bytes(data)
        with self.host(('head',)) as peer:
            self.assertIn('head', peer.names(),
                          'typed head provider is missing')
            for count, expected in ((0, b''), (1, b'a\n'),
                                    (2, b'a\n\x00\xff\n'), (256, data)):
                result = self.result(peer, 'head', {'path': 'data',
                                                    'lines': count})
                self.assertEqual(base64.b64decode(result['data']), expected)
            for count in (-1, 257, 1.5, True, '1'):
                reply = peer.call('head', {'path': 'data', 'lines': count})
                self.assertTrue(reply.get('error') or
                                reply['result'].get('isError'), reply)

    def test_cat_binary_bytes_and_workspace_refusals(self):
        import base64
        data = b'one\n\x00\xfftwo\n'
        (self.work / 'data').write_bytes(data)
        outside = self.base / 'outside'
        outside.write_bytes(b'private')
        (self.work / 'link').symlink_to(outside)
        os.mkfifo(self.work / 'fifo')
        os.link(outside, self.work / 'hard')
        (self.work / 'large').write_bytes(b'x' * 4097)
        before = outside.stat()
        with self.host(('cat',)) as peer:
            self.assertIn('cat', peer.names(), 'typed cat provider is missing')
            value = self.result(peer, 'cat', {'path': 'data'})
            self.assertEqual(value, {
                'encoding': 'base64',
                'data': base64.b64encode(data).decode('ascii'),
                'bytes': len(data)})
            for path in ('../outside', str(outside), 'link', 'fifo', 'hard',
                         'large', 'missing', '.', 'data/../data'):
                reply = peer.call('cat', {'path': path})
                self.assertTrue(reply.get('error') or
                                reply['result'].get('isError'), reply)
            for args in ({}, {'path': 4}, {'path': 'data', 'shell': 'x'}):
                reply = peer.call('cat', args)
                self.assertTrue(reply.get('error') or
                                reply['result'].get('isError'), reply)
        self.assertEqual(outside.read_bytes(), b'private')
        self.assertEqual(outside.stat().st_mtime_ns, before.st_mtime_ns)

    def test_pwd_is_workspace_identity_not_process_cwd(self):
        with self.host() as peer:
            self.assertIn('pwd', peer.names(), 'typed pwd provider is missing')
            value = self.result(peer, 'pwd', {})
            self.assertEqual(value, {'path': '.', 'scope': 'workspace'})
            self.assertNotIn(str(self.base), str(value))


if __name__ == '__main__':
    unittest.main()
