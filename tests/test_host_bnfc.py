"""Check generated parser linkage and main-host compatibility boundaries."""
import os
import re
import selectors
import signal
import subprocess
import time
from pathlib import Path
import unittest

import test_parser_baseline as baseline


class HostBnfc(unittest.TestCase):
    def test_main_links_generated_parser_without_manual_fallback(self):
        symbols = subprocess.check_output(['nm', str(baseline.PROGRAM)],
                                          text=True)
        names = set(re.findall(r'^\w+ \w (\S+)$', symbols, re.MULTILINE))
        self.assertTrue({'psInput', 'free_Input'} <= names,
                        'missing generated parser or destructor')
        self.assertFalse({'split_line', 'parse'} & names,
                         'linked a manual shell parser')


def run_host(case, data):
    return baseline.ParserBaseline.run_host(case, data)


class HostBoundaries(unittest.TestCase):
    setUp = baseline.ParserBaseline.setUp

    def test_whitespace_and_non_ascii_bytes(self):
        result = run_host(self, b"print\v'%s\\0'\f\xff a\\\vb 'a\fb'\r\n")
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, b'\xff\x00a\x0bb\x00a\x0cb\x00', b''))

    def test_no_execution_for_unsupported_operators(self):
        for operator in (b'&', b';'):
            with self.subTest(operator=operator):
                result = run_host(self, b'mark started' + operator + b'x\n')
                self.assertFalse(self.marker.exists())
                self.assertEqual((result.returncode, result.stderr),
                                 (2, b'aishell: pipeline syntax error\n'))

    def test_input_redirection_preserves_file_bytes_and_next_shell_line(self):
        source = self.home / 'input bytes'
        data = b'\x00\xff\r\nfile\x00tail'
        source.write_bytes(data)
        result = run_host(self, b"copy < 'input bytes'\nprint NEXT\n")
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, data + b'NEXT', b''))
        self.assertEqual(source.read_bytes(), data)

    def test_input_redirection_can_feed_the_first_stage(self):
        data = bytes(range(256)) * 1024
        (self.home / 'input').write_bytes(data)
        (self.home / 'link to input').symlink_to('input')
        result = run_host(self, rb'copy<link\ to\ input|copy' + b'\n')
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, data, b''))

    def test_input_setup_failures_prevent_all_stages(self):
        (self.home / 'directory').mkdir()
        os.mkfifo(self.home / 'fifo')
        (self.home / 'fifo-link').symlink_to('fifo')
        for target in (b'absent', b'directory', b'fifo', b'fifo-link'):
            with self.subTest(target=target):
                result = run_host(self, b'mark started < ' + target + b'|copy\n')
                self.assertEqual((result.returncode, result.stdout),
                                 (1, b''), result.stderr)
                self.assertIn(b'aishell: ' + target + b': ', result.stderr)
                self.assertFalse(self.marker.exists())
        self.assertFalse((self.home / 'absent').exists())

    def test_malformed_input_redirection_does_not_run_valid_prefix(self):
        (self.home / 'input').touch()
        for tail in (b'<', b'<<input', b'<input<input', b'<input extra',
                     b'<input|', b'|copy<input', b'<input > out'):
            with self.subTest(tail=tail):
                result = run_host(self, b'mark started ' + tail + b'\n')
                self.assertEqual((result.returncode, result.stdout,
                                  result.stderr),
                                 (2, b'', b'aishell: pipeline syntax error\n'))
                self.assertFalse(self.marker.exists())
                self.assertFalse((self.home / 'out').exists())

    def test_input_redirection_cannot_run_a_host_control(self):
        (self.home / 'input').touch()
        result = run_host(self, b':quit < input\nprint NEXT\n')
        self.assertEqual((result.returncode, result.stdout), (0, b'NEXT'))
        self.assertIn(b'cannot redirect input', result.stderr)

    def test_output_redirection_on_final_stage_preserves_binary_bytes(self):
        data = bytes(range(256)) * 1024
        (self.home / 'input').write_bytes(data)
        target = self.home / 'output file'
        target.touch()
        (self.home / 'output-link').symlink_to(target.name)
        result = run_host(self, b'copy<input|copy>output-link\nprint NEXT\n')
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, b'NEXT', b''))
        self.assertEqual(target.read_bytes(), data)
        self.assertTrue((self.home / 'output-link').is_symlink())

    def test_output_setup_failures_prevent_all_stages(self):
        (self.home / 'directory').mkdir()
        os.mkfifo(self.home / 'fifo')
        (self.home / 'fifo-link').symlink_to('fifo')
        (self.home / 'dangling').symlink_to('absent')
        for target in (b'directory', b'fifo', b'fifo-link', b'dangling',
                       b'absent/file', b"''"):
            with self.subTest(target=target):
                result = run_host(self, b'mark started|copy>' + target + b'\n')
                self.assertEqual((result.returncode, result.stdout),
                                 (1, b''), result.stderr)
                path = b'' if target == b"''" else target
                self.assertIn(b'aishell: ' + path + b': ', result.stderr)
                self.assertFalse(self.marker.exists())
        self.assertEqual(list((self.home / 'directory').iterdir()), [])
        self.assertFalse((self.home / 'absent').exists())

    def test_malformed_output_redirection_has_no_prefix_effects(self):
        target = self.home / 'out'
        target.write_bytes(b'keep')
        for tail in (b'>', b'>>out', b'>out>out', b'>out extra', b'>out|',
                     b'>out|copy', b'|copy>out&', b'>out < input'):
            with self.subTest(tail=tail):
                result = run_host(self, b'mark started ' + tail + b'\n')
                self.assertEqual((result.returncode, result.stdout,
                                  result.stderr),
                                 (2, b'', b'aishell: pipeline syntax error\n'))
                self.assertFalse(self.marker.exists())
                self.assertEqual(target.read_bytes(), b'keep')

    def test_output_redirection_checks_all_routes_before_truncating(self):
        target = self.home / 'out'
        target.write_bytes(b'keep')
        for line, status, diag in (
                (b':quit>out', 2, b'cannot redirect output'),
                (b'mark started|missing>out', 127, b'unknown command'),
                (b'mark started<absent|copy>out', 1, b'absent')):
            with self.subTest(line=line):
                result = run_host(self, line + b'\n')
                self.assertEqual((result.returncode, result.stdout),
                                 (status, b''), result.stderr)
                self.assertIn(diag, result.stderr)
                self.assertFalse(self.marker.exists())
                self.assertEqual(target.read_bytes(), b'keep')

    def test_argument_limit_is_checked_before_any_stage_runs(self):
        result = run_host(self, b'mark started' + b' x' * 255 + b'\n')
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertFalse(self.marker.exists())
        result = run_host(self, b'mark started' + b' x' * 254 + b'\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(self.marker.exists())

    def test_max_arguments_in_final_stage_at_stage_limit(self):
        line = b'copy|' * 31 + b"print '%s'" + b" ''" * 254
        result = run_host(self, line + b'\n')
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, b'', b''))

    def test_near_max_line_invalid_lists_do_not_execute(self):
        for line in (b'mark started' + b' x' * 32000,
                     b'mark started' + b'|x' * 32000,
                     b'mark started' + b' x' * 32000 + b'|'):
            with self.subTest(length=len(line)):
                result = run_host(self, line + b'\n')
                self.assertFalse(self.marker.exists())
                self.assertEqual((result.returncode, result.stdout,
                                  result.stderr),
                                 (2, b'', b'aishell: pipeline syntax error\n'))


class Background(unittest.TestCase):
    setUp = baseline.ParserBaseline.setUp
    START = rb'^aishell: \[(\d+)\] started$'
    DONE = rb'^aishell: \[(\d+)\] done \(7\)$'

    def test_gated_job_returns_control_then_is_reported_and_reaped(self):
        worker = self.home / 'worker'
        worker.write_text(
            '#!/usr/bin/python3\n'
            'import os, pathlib, time\n'
            'assert os.read(0, 1) == b""\n'
            'print(f"READY {os.getpid()}", flush=True)\n'
            'until = time.monotonic() + 20\n'
            'while not pathlib.Path("release").exists():\n'
            '    if time.monotonic() >= until:\n'
            '        raise SystemExit(99)\n'
            '    time.sleep(0.01)\n'
            'raise SystemExit(7)\n')
        worker.chmod(0o700)
        command = [baseline.PROGRAM, '--no-mcp', '--catalog', self.catalog,
                   '--external', f'worker={worker}',
                               '--external', 'print=/usr/bin/printf']
        proc = subprocess.Popen(command, cwd=self.home, env={'HOME': str(self.home), 'PATH': '/nonexistent'},
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, start_new_session=True)
        def cleanup():
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGKILL)
            proc.wait(timeout=5)
            for stream in (proc.stdin, proc.stdout, proc.stderr):
                stream.close()

        self.addCleanup(cleanup)
        out, err = bytearray(), bytearray()
        with selectors.DefaultSelector() as sel:
            sel.register(proc.stdout, selectors.EVENT_READ, out)
            sel.register(proc.stderr, selectors.EVENT_READ, err)

            def read_until(predicate):
                end = time.monotonic() + 5
                while not predicate():
                    remaining = end - time.monotonic()
                    if remaining <= 0 or not sel.get_map():
                        self.fail(f'timeout or EOF; stdout={bytes(out)!r}; '
                                  f'stderr={bytes(err)!r}')
                    for key, _ in sel.select(remaining):
                        chunk = os.read(key.fd, 4096)
                        if chunk:
                            key.data.extend(chunk)
                        else:
                            sel.unregister(key.fileobj)

            def send(data):
                proc.stdin.write(data)
                proc.stdin.flush()

            def ready():
                return re.search(rb'^READY (\d+)\n', out, re.M)

            def started():
                return re.search(self.START, err, re.M)

            def done():
                return list(re.finditer(self.DONE, err, re.M))

            send(b"worker &\nprint 'FOREGROUND\\n'\n")
            read_until(lambda: ready() and started() and b'FOREGROUND\n' in out
                       or b'syntax error' in err)
            self.assertIsNotNone(ready(), bytes(err))
            self.assertIsNotNone(started(), bytes(err))
            self.assertIn(b'FOREGROUND\n', out)
            pid = int(ready().group(1))
            job = started().group(1)
            children = Path(f'/proc/{proc.pid}/task/{proc.pid}/children')
            self.assertIn(str(pid), children.read_text().split())
            self.assertEqual(done(), [], bytes(err))
            (self.home / 'release').touch()

            # Completion must wake the idle shell with stdin still open.
            status_path = Path(f'/proc/{pid}/stat')
            read_until(done)
            self.assertEqual([m.group(1) for m in done()], [job], bytes(err))
            self.assertNotIn(str(pid), children.read_text().split())
            self.assertFalse(status_path.exists(), 'worker was not reaped')

            send(b':quit\n')
            proc.stdin.close()
            read_until(lambda: not sel.get_map())
            self.assertEqual(proc.wait(timeout=5), 0, bytes(err))
            self.assertEqual([m.group(1) for m in done()], [job], bytes(err))


    def test_background_rejects_unsupported_lines_without_effects(self):
        for tail in (b'& &', b'& extra', b'| copy &', b'>out &', b'<in &'):
            with self.subTest(tail=tail):
                result = run_host(self, b'mark started ' + tail + b'\n')
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertFalse(self.marker.exists())
                self.assertFalse((self.home / 'out').exists())
        result = run_host(self, b':quit &\nprint NEXT\n')
        self.assertEqual((result.returncode, result.stdout), (0, b'NEXT'))
        self.assertIn(b'background requires an external command', result.stderr)
        result = run_host(self, b'missing &\n')
        self.assertEqual(result.returncode, 127, result.stderr)
        self.assertNotIn(b'started', result.stderr)

    def test_shutdown_reports_jobs_without_changing_foreground_status(self):
        for shutdown in (b'', b':quit\nprint BAD\n'):
            with self.subTest(shutdown=shutdown):
                result = baseline.ParserBaseline.run_host(
                    self, b'print "%s" \'two words\' &\nfail\n' + shutdown,
                    '--external', 'fail=/bin/false')
                self.assertEqual((result.returncode, result.stdout),
                                 (1, b'two words'), result.stderr)
                self.assertRegex(result.stderr,
                                 rb'\Aaishell: \[(\d+)\] started\n'
                                 rb'aishell: \[\1\] done \(0\)\n\Z')

    def test_spawn_failure_does_not_track_a_job(self):
        result = baseline.ParserBaseline.run_host(
            self, b'broken &\n', '--external', f'broken={self.home}/absent')
        self.assertEqual(result.returncode, 126, result.stderr)
        self.assertIn(b'absent', result.stderr)
        self.assertNotRegex(result.stderr, rb'started|done')

    def test_full_job_table_rejects_launch_and_reaps_every_admitted_child(self):
        worker = self.home / 'gate'
        worker.write_text(
            '#!/usr/bin/python3\n'
            'from pathlib import Path\n'
            'import os, signal, time\n'
            'until = time.monotonic() + 5\n'
            'while not Path("release").exists():\n'
            '    if time.monotonic() >= until: raise SystemExit(99)\n'
            '    time.sleep(0.01)\n'
            'os.kill(os.getpid(), signal.SIGTERM)\n')
        worker.chmod(0o700)
        result = baseline.ParserBaseline.run_host(
            self, b'gate &\n' * 17 + b'mark release\n',
            '--external', f'gate={worker}')
        self.assertEqual((result.returncode, result.stdout), (0, b''),
                         result.stderr)
        starts = re.findall(self.START, result.stderr, re.M)
        completions = re.findall(rb'^aishell: \[(\d+)\] done \(143\)$',
                                 result.stderr, re.M)
        self.assertEqual(len(set(starts)), 16, result.stderr)
        self.assertCountEqual(starts, completions)
        self.assertEqual(result.stderr.count(b'background job limit reached'), 1)
