"""Exercise the opt-in execution ABI in the empty host."""
import json
import os
from pathlib import Path
import subprocess
import unittest

import test_empty_host as fixtures

ROOT = fixtures.ROOT


class WorkerHost(unittest.TestCase):
    home: Path
    env: dict[str, str]
    setUp = fixtures.EmptyHost.setUp
    catalog = fixtures.EmptyHost.catalog
    bundle = fixtures.EmptyHost.bundle
    run_host = fixtures.EmptyHost.run_host

    @classmethod
    def setUpClass(cls):
        cls.program = Path(os.environ.get('AISHELL_TEST_PROGRAM',
                                         ROOT / 'build/aishell')).absolute()

    def worker_bundle(self, name='sample', size='sizeof(extension)', version=1,
                      mutate=None):
        entry = self.bundle(name, (name,))
        source = self.home / (name + '.c')
        with source.open('a') as out:
            out.write('''
#include <stdint.h>
#include <unistd.h>
#include <sys/syscall.h>
/* Independent ABI fixture: do not share host implementation definitions. */
typedef struct {
    uint32_t size, version;
    int input, output, error, cancel_fd;
    void *context;
    int (*cancelled)(void *);
} stage_v1;
typedef struct {
    uint32_t size;
    const char *name;
    int (*prepare)(int, char **, void **);
    int (*run)(void *, const stage_v1 *);
    void (*destroy)(void *);
} worker_v1;
typedef struct {
    uint32_t size, version;
    size_t count;
    const worker_v1 *commands;
} execution_v1;
static int prepare(int argc, char **argv, void **state) {
    (void)argc; (void)argv; *state = NULL; return 0;
}
static int worker(void *state, const stage_v1 *io) {
    (void)state;
    dprintf(io->output, "%ld %ld\\n", (long)getpid(),
            (long)syscall(SYS_gettid));
    return 9;
}
static void destroy(void *state) { (void)state; }
AISHELL_EXPORT const execution_v1 *aishell_execution_entry_v1(void) {
    static const worker_v1 commands[] = {
        {sizeof(worker_v1), "NAME", prepare, worker, destroy}
    };
    static const execution_v1 extension = {SIZE, VERSION, 1, commands};
    return &extension;
}
'''.replace('NAME', name).replace('SIZE,', size + ',')
                      .replace('VERSION,', str(version) + ','))
        if mutate:
            text = source.read_text()
            for before, after in mutate:
                self.assertIn(before, text)
                text = text.replace(before, after)
            source.write_text(text)
        subprocess.run(['gcc-13', '-shared', '-fPIC', '-Isrc', str(source),
                        '-o', str(self.home / entry['path'] / 'lib' /
                                  (name + '.so'))], cwd=ROOT, check=True)
        return entry

    def native_catalog(self):
        import sys
        import shlex
        sys.path.insert(0, str(ROOT / 'scripts'))
        from build_catalog import read_command
        entry = self.bundle('cat', ('cat',))
        target = self.home / entry['path']
        command = ['gcc-13', '-shared', '-fPIC', '-fvisibility=hidden',
                   '-Isrc', '-Ibuild/module-deps/argtable3/include',
                   '-DMODULE_HEADER="cmd_cat.h"', '-DMODULE_SPEC=cmd_cat_spec',
                   '-DMODULE_EXECUTION=cmd_cat_worker', 'src/module_entry.c',
                   'src/cmd_cat.c', 'src/cmd_metadata.c',
                   '-Lbuild/module-deps/argtable3/lib', '-largtable3', '-lm']
        metadata_library = self.home / 'metadata-cat.so'
        subprocess.run([*command, '-o', str(metadata_library)],
                       cwd=ROOT, check=True)
        metadata = read_command(metadata_library, 'cat')
        flags = shlex.split(os.environ.get('AISHELL_TEST_MODULE_FLAGS', ''))
        subprocess.run([*command, *flags, '-o', str(target / 'lib/cat.so')],
                       cwd=ROOT, check=True)
        entry['description'] = metadata['summary']
        manifest_path = target / 'pkg.json'
        manifest = json.loads(manifest_path.read_text())
        manifest['description'] = metadata['summary']
        manifest_path.write_text(json.dumps(manifest))
        (target / 'metadata/commands.json').write_text(json.dumps({
            'schema_version': 2, 'package': 'cat', 'version': '1.0.0',
            'commands': [metadata]}))
        return self.catalog([entry])

    def test_native_cat_reads_redirected_input(self):
        catalog = self.native_catalog()
        data = b'\x00\xff\r\nworker\x00tail'
        (self.home / 'input').write_bytes(data)
        result = self.run_host('--no-mcp', '--catalog', str(catalog),
                               '--load', 'cat', '--external',
                               'print=/usr/bin/printf',
                               data=b'cat < input\nprint NEXT\n')
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, data + b'NEXT', b''))

    def test_hidden_internal_cannot_republish_over_external(self):
        entry = self.bundle()
        library = self.home / entry['path'] / 'lib/sample.so'
        source = self.home / 'collision.c'
        source.write_text('#include "module_runtime.h"\n'
                          'int main(int argc, char **argv) { (void)argc;\n'
                          'const aishell_host_v1 *h=module_runtime_api();\n'
                          'const char *paths[]={argv[1]}, *names[]={"sample"};\n'
                          'if(h->activate(0,"sample","1.0.0",paths,names,1,1)) '
                          'return 1;\n'
                          'h->hide_package(0,"sample");\n'
                          'if(module_runtime_external_add("sample=/bin/true")) '
                          'return 2;\n'
                          'return h->activate(0,"sample","1.0.0",paths,names,1,1)'
                          ' == -1 ? 0 : 3; }\n')
        exe = self.home / 'collision'
        subprocess.run(['gcc-13', '-Isrc', str(source), 'src/module_runtime.c',
                        '-ldl', '-o', str(exe)], cwd=ROOT, check=True)
        result = subprocess.run([str(exe), str(library)], capture_output=True,
                                timeout=3)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_empty_execution_plan_rejected(self):
        source = self.home / 'plan.c'
        source.write_text('#include "host_pipeline.h"\n'
                          'int main(void) { host_pipeline p = {0}; '
                          'return host_pipeline_execute(&p) == 2 ? 0 : 1; }\n')
        exe = self.home / 'plan'
        subprocess.run(['gcc-13', '-Isrc', '-pthread', str(source),
                        'src/host_execute.c', 'src/module_runtime.c', '-ldl',
                        '-o', str(exe)], cwd=ROOT, check=True)
        result = subprocess.run([str(exe)], capture_output=True, timeout=3)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_closed_standard_input_rejected_before_loading(self):
        path = self.catalog([self.worker_bundle()])
        result = subprocess.run([str(self.program), '--catalog', str(path),
                                 '--load', 'sample', 'sample'],
                                preexec_fn=lambda: os.close(0),
                                capture_output=True, env=self.env,
                                cwd=self.home, timeout=4)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_worker_rejects_standard_pipe_with_wrong_access(self):
        import fcntl

        path = self.catalog([self.worker_bundle()])
        command = [str(self.program), '--catalog', str(path), '--load',
                   'sample', 'sample']
        payload = b'existing pipe data\n'
        for stream in ('stdin', 'stdout', 'stderr'):
            with self.subTest(stream=stream):
                reader, writer = os.pipe()
                self.addCleanup(os.close, reader)
                with os.fdopen(writer, 'wb', buffering=0) as out:
                    self.assertEqual(out.write(payload), len(payload))
                    borrowed = writer if stream == 'stdin' else reader
                    flags = fcntl.fcntl(borrowed, fcntl.F_GETFL)
                    result = subprocess.run(
                        command, env=self.env, cwd=self.home, timeout=3,
                        stdin=writer if stream == 'stdin' else subprocess.DEVNULL,
                        stdout=reader if stream == 'stdout' else subprocess.PIPE,
                        stderr=reader if stream == 'stderr' else subprocess.PIPE)
                    self.assertEqual(fcntl.fcntl(borrowed, fcntl.F_GETFL), flags)
                self.assertEqual(os.read(reader, 4096), payload)
                self.assertEqual(os.read(reader, 1), b'')
                if stream != 'stdout':
                    self.assertEqual(result.stdout, b'')
                if stream != 'stderr':
                    self.assertEqual(result.stderr, b'')
                self.assertEqual(result.returncode, 1)

    def standalone_cat(self):
        exe = self.home / 'standalone-cat'
        subprocess.run(['gcc-13', '-Isrc', '-Ibuild/module-deps/argtable3/include',
                        'src/cat_main.c', 'src/cmd_cat.c', 'src/cmd_metadata.c',
                        '-Lbuild/module-deps/argtable3/lib', '-largtable3', '-lm',
                        '-o', str(exe)], cwd=ROOT, check=True)
        return exe

    def test_legacy_cat_nonblocking_input_does_not_spin(self):
        exe = self.standalone_cat()
        import fcntl
        read, write = os.pipe()
        self.addCleanup(os.close, read)
        self.addCleanup(os.close, write)
        fcntl.fcntl(read, fcntl.F_SETFL, os.O_NONBLOCK)
        try:
            result = subprocess.run([str(exe)], stdin=read, capture_output=True,
                                    env=self.env, cwd=self.home, timeout=2)
        except subprocess.TimeoutExpired:
            self.fail('legacy read spins on EAGAIN')
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_worker_argument_limit_rejected_without_corruption(self):
        path = self.catalog([self.worker_bundle()])
        result = self.run_host('--catalog', str(path), '--load', 'sample',
                               'sample', *['x'] * 300)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b'')

    def test_native_cat_large_mixed_binary_pipeline(self):
        path = self.native_catalog()
        data = bytes(range(256)) * 8192
        source = self.home / 'binary data'
        source.write_bytes(data)
        result = self.run_host('--catalog', str(path), '--load', 'cat',
                               '--external', 'copy=/usr/bin/cat',
                               data=('cat "' + str(source) +
                                     '"|copy|cat|cat\n:quit\n').encode())
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, data)

    def test_uncooperative_external_is_killed_and_reaped_with_deadline(self):
        import signal
        import select
        import time
        source = self.home / 'ignore.c'
        source.write_text('#include <signal.h>\n#include <unistd.h>\n'
                          'int main(void) { signal(SIGINT,SIG_IGN); '
                          'signal(SIGQUIT,SIG_IGN); signal(SIGTERM,SIG_IGN); '
                          'write(2,"ready\\n",6); for(;;) pause(); }\n')
        exe = self.home / 'ignore'
        subprocess.run(['gcc-13', str(source), '-o', str(exe)], check=True)
        program = Path(os.environ.get('AISHELL_FAULT_PROGRAM',
                                      ROOT / 'build/aishell-fault'))
        p = subprocess.Popen([str(program), '--external', 'ignore=' + str(exe),
                              'ignore'], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, env=self.env, cwd=self.home)
        self.addCleanup(self.close_process, p)
        assert p.stderr is not None
        self.assertTrue(select.select([p.stderr], [], [], 3)[0])
        self.assertEqual(p.stderr.readline(), b'ready\n')
        start = time.monotonic()
        p.send_signal(signal.SIGQUIT)
        out, errors = p.communicate(timeout=3)
        self.assertGreaterEqual(time.monotonic() - start, 0.20)
        self.assertEqual(p.returncode, 131, errors)
        self.assertEqual(out, b'')
        self.assertIn(b'fds=0 threads=0 joins=0 children=1 reaps=1', errors)

    def test_interrupt_cancels_external_but_keeps_host(self):
        source = self.home / 'wait.c'
        source.write_text('#include <unistd.h>\nint main(void) {\n'
                          'char b; write(2,"ready\\n",6); '
                          'while(read(0,&b,1)>0){} return 0; }\n')
        exe = self.home / 'wait'
        subprocess.run(['gcc-13', str(source), '-o', str(exe)], check=True)
        p = subprocess.Popen([str(self.program), '--external', 'wait=' + str(exe)],
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, env=self.env, cwd=self.home)
        self.addCleanup(self.close_process, p)
        p.stdin.write(b'wait\n')
        p.stdin.flush()
        import select
        import signal
        self.assertTrue(select.select([p.stderr], [], [], 3)[0])
        self.assertEqual(p.stderr.readline(), b'ready\n')
        p.send_signal(signal.SIGINT)
        import time
        deadline = time.monotonic() + 4
        children = Path('/proc', str(p.pid), 'task', str(p.pid), 'children')
        while p.poll() is None and children.read_text().strip():
            self.assertLess(time.monotonic(), deadline,
                            'external child was not reaped')
            time.sleep(0.005)
        out, errors = p.communicate(b':quit\n', timeout=4)
        self.assertEqual(p.returncode, 130, errors)
        self.assertEqual(out, b'')

    def test_external_pipeline_moves_large_binary_bytes(self):
        data = bytes(range(256)) * 8192
        source = self.home / 'binary'
        source.write_bytes(data)
        result = self.run_host('--external', 'copy=/usr/bin/cat',
                               data=('copy "' + str(source) +
                                     '"|copy|copy\n:quit\n').encode())
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, data)

    def test_external_status_survives_inherited_sigchld_ignore(self):
        import signal

        opts = [str(self.program), '--external', 'ok=/bin/true',
                '--external', 'fail=/bin/false']
        for args, data, expected in [(['ok'], b'', 0), (['fail'], b'', 1),
                                     ([], b'fail|ok\n:quit\n', 0)]:
            with self.subTest(args=args, data=data):
                result = subprocess.run(
                    [*opts, *args], input=data, capture_output=True,
                    env=self.env, cwd=self.home, timeout=4,
                    preexec_fn=lambda: signal.signal(signal.SIGCHLD,
                                                     signal.SIG_IGN))
                self.assertEqual(result.returncode, expected, result.stderr)
                self.assertEqual(result.stdout, b'')

    def test_background_completion_preserves_last_pipe_reader(self):
        program = Path(os.environ.get('AISHELL_FAULT_PROGRAM',
                                      ROOT / 'build/aishell-fault'))
        for end in (b'', b':quit\n'):
            with self.subTest(end=end):
                reader, writer = os.pipe()
                try:
                    env = dict(self.env, AISHELL_NOTICE_READER=str(reader))
                    proc = subprocess.Popen(
                        [str(program), '--no-mcp', '--external', 'ok=/bin/true',
                         '--external', 'fail=/bin/false'], stdin=subprocess.PIPE,
                        stdout=subprocess.PIPE, stderr=writer, env=env,
                        cwd=self.home, pass_fds=(reader,))
                finally:
                    os.close(reader)
                    os.close(writer)
                self.addCleanup(self.close_process, proc)
                out, _ = proc.communicate(b'ok &\nfail\n' + end, timeout=4)
                self.assertEqual(proc.returncode, 1, out)
                self.assertEqual(out, b'completion hit EPIPE\n')

    def test_background_completion_drops_unwritable_notice(self):
        self.program = Path(os.environ.get('AISHELL_FAULT_PROGRAM',
                                           ROOT / 'build/aishell-fault'))
        self.env['AISHELL_FAULT'] = 'background-notice-eagain'
        for end in (b'', b':quit\n'):
            with self.subTest(end=end):
                result = self.run_host('--no-mcp', '--external', 'ok=/bin/true',
                                       '--external', 'fail=/bin/false',
                                       data=b'ok &\nfail\n' + end)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(result.stdout, b'completion hit EAGAIN\n')
                self.assertRegex(result.stderr, rb'(?m)^aishell: \[\d+\] started$')
                self.assertIn(b'AUDIT fds=0 threads=2 joins=2 children=2 reaps=2',
                              result.stderr)

    def test_partial_launch_and_construction_signals_have_exact_cleanup(self):
        import re
        path = self.native_catalog()
        self.program = Path(os.environ.get('AISHELL_FAULT_PROGRAM',
                                           ROOT / 'build/aishell-fault'))
        # Each audit tuple is (fd delta, starts, joins, spawns, reaps).
        scenarios = [
            ('pipe2', 'cat|cat', 1, (0, 0, 0, 0, 0)),
            ('wake-signal', 'cat|cat', 130, (0, 0, 0, 0, 0)),
            ('thread2', 'cat /dev/zero|cat|copy', 1, (0, 1, 1, 0, 0)),
            ('spawn1', 'cat|copy|cat', 1, (0, 1, 1, 0, 0)),
            ('spawn2', 'copy /dev/zero|copy|cat', 1, (0, 0, 0, 1, 1)),
            ('thread-signal', 'cat|cat|copy|cat', 130, (0, 2, 2, 0, 0)),
            ('spawn-signal', 'cat|copy|cat|copy', 131, (0, 1, 1, 1, 1)),
        ]
        for mode, script, expected, audit in scenarios:
            with self.subTest(mode=mode):
                self.env['AISHELL_FAULT'] = mode
                # The audit spans first pipe creation through process exit.
                # Do not include the independent MCP shutdown in that delta.
                result = self.run_host('--no-mcp', '--catalog', str(path),
                                       '--load', 'cat',
                                       '--external', 'copy=/usr/bin/cat',
                                       data=(script + '\n:quit\n').encode())
                self.assertEqual(result.returncode, expected, result.stderr)
                match = re.search(rb'AUDIT fds=(-?\d+) threads=(\d+) '
                                  rb'joins=(\d+) children=(\d+) reaps=(\d+)',
                                  result.stderr)
                self.assertIsNotNone(match, result.stderr)
                assert match is not None
                print('cleanup ' + mode + ': ' + match.group().decode())
                self.assertEqual(tuple(map(int, match.groups())), audit,
                                 result.stderr)
                self.assertEqual(result.stdout, b'')

    def test_extension_callback_sizes_names_and_nulls_rejected(self):
        cases = [
            [('sizeof(worker_v1), "sample"', '8, "sample"')],
            [('"sample", prepare, worker, destroy',
              '"foreign", prepare, worker, destroy')],
            [('prepare, worker, destroy', 'NULL, worker, destroy')],
            [('prepare, worker, destroy', 'prepare, NULL, destroy')],
            [('prepare, worker, destroy', 'prepare, worker, NULL')],
            [('1, 1, commands}', '1, 0, commands}')],
            [('return &extension;', 'return NULL;')],
        ]
        for mutations in cases:
            with self.subTest(mutations=mutations):
                path = self.catalog([self.worker_bundle(mutate=mutations)])
                result = self.run_host('--catalog', str(path), '--load', 'sample',
                                       '--loaded-json')
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(result.stdout, b'')

    def test_worker_cannot_load_hide_or_change_exit_state(self):
        foreign = self.bundle('foreign', ('foreign',))
        mutations = [
            ('static const cmd_spec_t spec =',
             'static const aishell_host_v1 *saved_host;\n'
             'static const cmd_spec_t spec ='),
            ('(void)host;', 'saved_host = host;'),
            ('*state = NULL;', '*state = argv;'),
            ('dprintf(io->output, "%ld %ld\\n", (long)getpid(),\n'
             '            (long)syscall(SYS_gettid));',
             'char **args = state;\n'
             '    const char *paths[] = {args[1]}, *names[] = {"foreign"};\n'
             '    int a = saved_host->activate(NULL,"foreign","1.0.0",\n'
             '                                 paths,names,1,1);\n'
             '    int b = saved_host->inspect_command(NULL,args[1]) == NULL;\n'
             '    saved_host->hide_package(NULL,"sample");\n'
             '    saved_host->request_exit(NULL);\n'
             '    dprintf(io->output,"denied %d %d\\n",a,b);'),
        ]
        path = self.catalog([foreign, self.worker_bundle(mutate=mutations)])
        self.env['MARKER'] = str(self.home / 'marker')
        command = 'sample ' + str(self.home / foreign['path'] / 'lib/foreign.so')
        result = self.run_host('--catalog', str(path), '--load', 'sample',
                               data=(command + '\n:loaded --json\n' + command +
                                     '\n:quit\n').encode())
        self.assertEqual(result.returncode, 9, result.stderr)
        lines = result.stdout.splitlines()
        self.assertEqual(lines[0], b'denied -1 1')
        self.assertEqual(lines[2], b'denied -1 1')
        self.assertEqual([p['name'] for p in json.loads(lines[1])['packages']],
                         ['sample'])
        self.assertEqual((self.home / 'marker').read_text(), 'loaded\n')

    def test_bytewise_stdin_ownership_for_binary_pipeline(self):
        path = self.native_catalog()
        data = bytes(range(256)) * 8192
        result = self.run_host('--catalog', str(path), '--load', 'cat',
                               '--external', 'copy=/usr/bin/cat',
                               data=b'cat|copy|cat\n' + data)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, data)

    def test_abi_extension_rejects_short_or_wrong_version(self):
        for size, version in [('8', 1), ('sizeof(extension)', 2)]:
            with self.subTest(size=size, version=version):
                path = self.catalog([self.worker_bundle(size=size,
                                                        version=version)])
                result = self.run_host('--catalog', str(path), '--load', 'sample',
                                       '--loaded-json')
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertEqual(result.stdout, b'')

    def test_missing_extension_stays_legacy_main_thread(self):
        path = self.catalog([self.bundle()])
        result = self.run_host('--catalog', str(path), '--load', 'sample', 'sample')
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertEqual(result.stdout, b'ran\n')

    def test_explicit_external_rejects_collisions_in_both_orders(self):
        path = self.catalog([self.bundle()])
        for selections in [('--load', 'sample', '--external', 'sample=/bin/true'),
                           ('--external', 'sample=/bin/true', '--load', 'sample')]:
            with self.subTest(selections=selections):
                result = self.run_host('--catalog', str(path), *selections,
                                       '--loaded-json')
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, b'')
        for mapping in [':quit=/bin/true', 'probe=true', 'probe=', '=x',
                        'probe=/bin/true; touch /tmp/never']:
            result = self.run_host('--external', mapping, 'probe')
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, b'')

    def test_path_impostor_is_never_run(self):
        impostor = self.home / 'sample'
        impostor.write_text('#!/bin/sh\necho impostor\n')
        impostor.chmod(0o700)
        self.env['PATH'] = str(self.home)
        result = self.run_host('sample')
        self.assertEqual(result.returncode, 127)
        self.assertEqual(result.stdout, b'')

    def test_pipeline_state_and_legacy_preflight_has_no_effects(self):
        path = self.catalog([self.bundle()])
        marker = self.home / 'marker'
        for command in [':load sample', ':loaded', ':quit', 'sample']:
            with self.subTest(command=command):
                result = self.run_host('--catalog', str(path), '--load', 'sample',
                                       '--external', 'effect=/usr/bin/touch',
                                       data=('effect ' + str(marker) + ' | ' +
                                             command + '\n:quit\n').encode())
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, b'')
                self.assertFalse(marker.exists())

    def test_pipeline_quotes_escapes_and_unsupported_syntax(self):
        result = self.run_host('--external', 'print=/usr/bin/printf',
                               '--external', 'copy=/usr/bin/cat',
                               data=b'print "%s\\n" "a|b" \'\' a\\|b |copy\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        # Backslash has the retained shell meaning inside double quotes.
        self.assertEqual(result.stdout, b'a|bnna|bn')
        for line in [b'|copy', b'copy|', b'copy||copy', b'copy >>file',
                     b'copy & &', b'copy;', b'copy "unterminated', b'copy \\']:
            result = self.run_host('--external', 'copy=/bin/true', data=line)
            self.assertEqual(result.returncode, 2, (line, result.stderr))
            self.assertEqual(result.stdout, b'')

    def test_line_limit_bounds_allocation_and_drains_to_next_command(self):
        self.program = Path(os.environ.get('AISHELL_FAULT_PROGRAM',
                                           ROOT / 'build/aishell-fault'))
        self.env['AISHELL_FAULT'] = 'line-allocation'
        opts = ('--external', 'ok=/bin/true',
                '--external', 'print=/usr/bin/printf')
        limit = 65536
        accepted = b'ok' + b' ' * (limit - 2)
        too_long = accepted + b' '
        self.assertEqual(self.run_host(*opts, data=accepted).returncode, 0)
        result = self.run_host(*opts, data=too_long)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stderr.count(b'syntax error'), 1, result.stderr)
        result = self.run_host(*opts, data=too_long + b'x' * (4 * limit) +
                               b'\nprint recovered\n:quit\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'recovered')
        self.assertEqual(result.stderr.count(b'syntax error'), 1, result.stderr)

    def test_native_cat_early_reader_exit_uses_last_stage_status(self):
        path = self.native_catalog()
        source = self.home / 'large'
        source.write_bytes(b'x' * 2097152)
        result = self.run_host('--catalog', str(path), '--load', 'cat',
                               '--external', 'head=/usr/bin/head',
                               data=('cat ' + str(source) +
                                     '|cat|head -c 7\n:quit\n').encode())
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'xxxxxxx')

    def test_pipeline_uses_nonzero_final_status(self):
        path = self.catalog([self.worker_bundle()])
        result = self.run_host('--catalog', str(path), '--load', 'sample',
                               '--external', 'copy=/usr/bin/cat',
                               data=b'copy /dev/null|sample\n:quit\n')
        self.assertEqual(result.returncode, 9, result.stderr)
        self.assertEqual(len(result.stdout.split()), 2)

    def test_invalid_worker_status_never_falls_back_to_legacy(self):
        for mutations, runs in [([('return 9;', 'return -1;')], True),
                                ([('*state = NULL; return 0;',
                                   '*state = NULL; return -1;')], False),
                                ([('return 9;', 'return 256;')], True)]:
            with self.subTest(mutations=mutations):
                path = self.catalog([self.worker_bundle(mutate=mutations)])
                opts = ('--catalog', str(path), '--load', 'sample',
                        '--external', 'ok=/bin/true')
                for result in (self.run_host(*opts, 'sample'),
                               self.run_host(*opts, data=b'ok|sample\n:quit\n')):
                    self.assertNotIn(b'ran', result.stdout)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertEqual(len(result.stdout.split()), 2 if runs else 0)

    def test_native_parse_failure_precedes_external_effect(self):
        path = self.native_catalog()
        marker = self.home / 'marker'
        result = self.run_host('--catalog', str(path), '--load', 'cat',
                               '--external', 'effect=/usr/bin/touch',
                               data=('effect ' + str(marker) +
                                     '|cat --invalid\n:quit\n').encode())
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(result.stdout, b'')
        self.assertFalse(marker.exists())
        self.assertIn(b'--invalid', result.stderr)

    def test_native_prepare_does_not_wait_for_full_stderr(self):
        import fcntl

        path = self.native_catalog()
        marker = self.home / 'marker'
        reader, writer = os.pipe2(os.O_NONBLOCK)
        self.addCleanup(os.close, reader)
        self.addCleanup(os.close, writer)
        flags = fcntl.fcntl(writer, fcntl.F_GETFL) & ~os.O_NONBLOCK
        capacity = fcntl.fcntl(writer, fcntl.F_GETPIPE_SZ)
        payload = b'x' * capacity
        self.assertEqual(os.write(writer, payload), capacity)
        fcntl.fcntl(writer, fcntl.F_SETFL, flags)
        try:
            result = subprocess.run(
                [str(self.program), '--catalog', str(path), '--load', 'cat',
                 '--external', 'effect=/usr/bin/touch'],
                input=f'effect {marker}|cat --invalid\n:quit\n'.encode(),
                stdout=subprocess.PIPE, stderr=writer, env=self.env,
                cwd=self.home, timeout=3)
        except subprocess.TimeoutExpired:
            self.fail('cat preparation waited for the full stderr pipe')
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, b'')
        self.assertFalse(marker.exists())
        self.assertEqual(fcntl.fcntl(writer, fcntl.F_GETFL), flags)
        self.assertEqual(os.read(reader, capacity), payload)

    def test_cat_parse_error_preserves_read_only_stderr_pipe(self):
        import fcntl

        path = self.native_catalog()
        commands = {
            'worker': [str(self.program), '--catalog', str(path),
                       '--load', 'cat', 'cat', '--invalid'],
            'legacy': [str(self.standalone_cat()), '--invalid'],
        }
        payload = b'existing pipe data\n'
        for mode, command in commands.items():
            with self.subTest(mode=mode):
                reader, writer = os.pipe()
                self.addCleanup(os.close, reader)
                with os.fdopen(writer, 'wb') as out:
                    self.assertEqual(os.write(out.fileno(), payload), len(payload))
                    flags = fcntl.fcntl(reader, fcntl.F_GETFL)
                    self.assertEqual(flags & os.O_ACCMODE, os.O_RDONLY)
                    result = subprocess.run(
                        command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                        stderr=reader, env=self.env, cwd=self.home, timeout=3)
                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, b'')
                self.assertEqual(fcntl.fcntl(reader, fcntl.F_GETFL), flags)
                self.assertEqual(os.read(reader, 4096), payload)

    def test_concurrent_cat_numbering_is_invocation_local(self):
        path = self.native_catalog()
        source = self.home / 'lines'
        source.write_bytes(b'a\nb\n')
        result = self.run_host('--catalog', str(path), '--load', 'cat',
                               data=('cat -n ' + str(source) +
                                     '|cat -n\n:quit\n').encode())
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout,
                         b'     1\t     1\ta\n     2\t     2\tb\n')

    def test_native_help_is_stage_output(self):
        path = self.native_catalog()
        result = self.run_host('--catalog', str(path), '--load', 'cat',
                               data=b'cat --help|cat\n:quit\n')
        reference = self.run_host('--catalog', str(path), '--load', 'cat',
                                  'cat', '--help')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, reference.stdout)
        self.assertTrue(result.stdout.startswith(b'Usage: cat'))

    def close_process(self, process):
        if process.poll() is None:
            process.kill()
        process.communicate(timeout=3)

    def wait_for_tasks(self, process, count):
        import time
        deadline = time.monotonic() + 4
        count += int(os.environ.get('AISHELL_TEST_RUNTIME_THREADS', '0'))
        while process.poll() is None and time.monotonic() < deadline:
            if len(list(Path('/proc', str(process.pid), 'task').iterdir())) == count:
                return
            time.sleep(0.005)
        self.fail('host did not reach task count ' + str(count))

    def stdio_snapshot(self, pid):
        return [(os.readlink(Path('/proc', str(pid), 'fd', str(fd))),
                 Path('/proc', str(pid), 'fdinfo', str(fd)).read_text()
                 .split('flags:\t')[1].splitlines()[0]) for fd in range(3)]

    def test_native_read_cancellation_retains_stdio_and_host(self):
        import signal
        path = self.native_catalog()
        p = subprocess.Popen([str(self.program), '--catalog', str(path),
                              '--load', 'cat'], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env=self.env, cwd=self.home)
        self.addCleanup(self.close_process, p)
        before = self.stdio_snapshot(p.pid)
        p.stdin.write(b'cat|cat\n')
        p.stdin.flush()
        self.wait_for_tasks(p, 3)
        self.assertEqual(self.stdio_snapshot(p.pid), before)
        p.send_signal(signal.SIGINT)
        self.wait_for_tasks(p, 1)
        self.assertEqual(self.stdio_snapshot(p.pid), before)
        out, errors = p.communicate(b':quit\n', timeout=4)
        self.assertEqual(p.returncode, 130, errors)
        self.assertEqual(out, b'')

    def test_native_blocked_output_cancellation(self):
        import signal
        path = self.native_catalog()
        source = self.home / 'large'
        source.write_bytes(b'x' * 2097152)
        p = subprocess.Popen([str(self.program), '--catalog', str(path),
                              '--load', 'cat'], stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env=self.env, cwd=self.home)
        self.addCleanup(self.close_process, p)
        p.stdin.write(('cat ' + str(source) + '|cat\n').encode())
        p.stdin.flush()
        self.wait_for_tasks(p, 3)
        p.send_signal(signal.SIGQUIT)
        self.wait_for_tasks(p, 1)  # Do not drain output to make cancellation pass.
        out, errors = p.communicate(b':quit\n', timeout=4)
        self.assertEqual(p.returncode, 131, errors)
        self.assertEqual(out, b'x' * len(out))
        self.assertLess(len(out), source.stat().st_size)

    def test_external_is_child_with_explicit_absolute_registration(self):
        source = self.home / 'pid.c'
        source.write_text('#include <stdio.h>\n#include <unistd.h>\n'
                          'int main(void) { printf("%ld\\n", '
                          '(long)getpid()); return 4; }\n')
        exe = self.home / 'pid'
        subprocess.run(['gcc-13', str(source), '-o', str(exe)], check=True)
        p = subprocess.Popen([str(self.program), '--external', 'probe=' + str(exe),
                              'probe'], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, env=self.env, cwd=self.home)
        out, errors = p.communicate(timeout=10)
        self.assertEqual(p.returncode, 4, errors)
        self.assertNotEqual(int(out), p.pid)

    def test_worker_runs_in_host_pid_on_other_thread(self):
        path = self.catalog([self.worker_bundle()])
        p = subprocess.Popen([str(self.program), '--catalog', str(path),
                              '--load', 'sample', 'sample'],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             env=self.env, cwd=self.home)
        out, errors = p.communicate(timeout=10)
        self.assertEqual(p.returncode, 9, errors)
        pid, tid = map(int, out.split())
        self.assertEqual(pid, p.pid)
        self.assertNotEqual(tid, p.pid)


if __name__ == '__main__':
    unittest.main()
