"""Check plain shell host controls without loading a command package."""
import json
import unittest
import test_empty_host as fixtures



class HostControls(unittest.TestCase):
    setUpClass = classmethod(fixtures.EmptyHost.setUpClass.__func__)
    tearDownClass = classmethod(fixtures.EmptyHost.tearDownClass.__func__)
    setUp = fixtures.EmptyHost.setUp
    run_host = fixtures.EmptyHost.run_host
    catalog = fixtures.EmptyHost.catalog
    bundle = fixtures.EmptyHost.bundle
    pkg_bundle = fixtures.EmptyHost.pkg_bundle

    def test_empty_host_lists_with_plain_subcommands(self):
        result = self.run_host('--no-mcp', data=(
            b'pkg available --json\npkg loaded --json\n'))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        self.assertEqual(result.stdout, (
            b'{"schema_version":1,"packages":[]}\n' * 2))


    def test_load_plain_then_exit_keeps_status_and_stops(self):
        entry = self.bundle()
        path = self.catalog([entry])
        result = self.run_host('--no-mcp', '--catalog', str(path), data=(
            b'pkg load "sample"\nsample\nexit\nsample\n'))
        self.assertEqual(result.returncode, 7, result.stderr)
        self.assertEqual(result.stdout, b'ran\n')
        self.assertEqual(result.stderr, b'')


    def test_colon_forms_are_unknown_and_do_not_stop(self):
        for command in (b':available', b':loaded', b':load all', b':quit'):
            with self.subTest(command=command):
                result = self.run_host('--no-mcp', data=command + b'\n')
                self.assertEqual(result.returncode, 127, result.stderr)
                self.assertEqual(result.stdout, b'')
                self.assertIn(b'unknown command', result.stderr)
        result = self.run_host('--no-mcp', data=(
            b':quit\npkg loaded --json\nexit\n'))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['packages'], [])

    def test_pkg_help_exists_empty_and_preserves_loaded_help(self):
        result = self.run_host('--no-mcp', 'pkg', '--help')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(b'pkg available [--json]', result.stdout)
        self.assertIn(b'pkg loaded [--json]', result.stdout)
        self.assertIn(b'pkg load NAME', result.stdout)
        entry = self.pkg_bundle()
        result = self.run_host('--no-mcp', '--catalog', str(self.catalog([entry])),
                               '--load', 'pkg', 'pkg', '--help')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(result.stdout.startswith(b'Usage: pkg list\n'))
        self.assertNotIn(b'pkg load NAME', result.stdout)


    def test_controls_cannot_escape_through_external_routes(self):
        for command in (b'pkg loaded --json', b'exit'):
            for suffix in (b' > out', b' < missing', b' | print BAD', b' &'):
                with self.subTest(command=command, suffix=suffix):
                    result = self.run_host('--no-mcp', '--external',
                                           'pkg=/usr/bin/printf', '--external',
                                           'exit=/usr/bin/printf',
                                           data=command + suffix + b'\n')
                    self.assertEqual(result.returncode, 2, result.stderr)
                    self.assertFalse((self.home / 'out').exists())
                    self.assertEqual(result.stdout, b'')

    def test_mcp_control_uses_plain_command_only(self):
        result = self.run_host('--no-mcp', data=b'mcp status\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, b'mcp: off\n')
        result = self.run_host('--no-mcp', data=b':mcp status\n')
        self.assertEqual(result.returncode, 127, result.stderr)
        self.assertEqual(result.stdout, b'')


    def test_exact_arguments_errors_help_and_eof(self):
        for args in [('pkg',), ('pkg', 'load'), ('pkg', 'load', 'all', 'extra'),
                     ('pkg', 'available', '--help'),
                     ('pkg', 'loaded', '--json', 'extra'), ('exit', '1'),
                     ('exit', '--help')]:
            with self.subTest(args=args):
                result = self.run_host('--no-mcp', *args)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, b'')
                expected = (b'main: usage: exit\n' if args[0] == 'exit' else
                            b'aishell: invalid host control; use pkg --help\n')
                self.assertEqual(result.stderr, expected)
        for data, status in [(b'', 0), (b'exit', 0), (b'unknown\n', 127),
                             (b'unknown\nexit', 127),
                             (b'exit BAD\npkg loaded --json\nexit\n', 0)]:
            with self.subTest(data=data):
                result = self.run_host('--no-mcp', data=data)
                self.assertEqual(result.returncode, status, result.stderr)
        for flag in ('-h', '--help'):
            result = self.run_host('--no-mcp', 'pkg', flag)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(b'pkg available [--json]', result.stdout)
            self.assertNotIn(b':load', result.stdout)

    def test_native_pkg_routes_and_no_option_aliases(self):
        entry = self.pkg_bundle()
        path = self.catalog([entry])
        for op in ('--available', '--loaded', '--load'):
            result = self.run_host('--no-mcp', '--catalog', str(path),
                                   '--load', 'pkg', 'pkg', op)
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertEqual(result.stdout, b'')
        result = self.run_host('--no-mcp', '--catalog', str(path), data=(
            b'pkg load pkg\npkg list\npkg available --json\n'
            b'pkg loaded --json\nexit\n'))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        lines = result.stdout.splitlines()
        self.assertEqual(lines[0], ('pkg ' + entry['version'] + ' active').encode())
        rows = [json.loads(line) for line in lines[1:]]
        self.assertEqual([p['name'] for p in rows[0]['packages']], ['pkg'])
        self.assertEqual([p['name'] for p in rows[1]['packages']], ['pkg'])

    def test_name_conflicts_cannot_replace_host_controls(self):
        entry = self.bundle('conflicts', ('available', 'exit', 'pkg'))
        path = self.catalog([entry])
        result = self.run_host('--no-mcp', '--catalog', str(path), data=(
            b'pkg load conflicts\npkg loaded --json\navailable\nexit\n'
            b'available\n'))
        self.assertEqual(result.returncode, 7, result.stderr)
        rows = result.stdout.splitlines()
        self.assertEqual(json.loads(rows[0])['packages'][0]['name'], 'conflicts')
        self.assertEqual(rows[1:], [b'ran'])
        self.assertEqual(result.stderr, b'')
        # Non-reserved pkg arguments still reach the selected command.
        result = self.run_host('--no-mcp', '--catalog', str(path),
                               '--load', 'conflicts', 'pkg', 'info', 'anything')
        self.assertEqual((result.returncode, result.stdout), (7, b'ran\n'))

    def test_load_all_retains_partial_progress_and_empty_success(self):
        result = self.run_host('--no-mcp', data=b'pkg load all\nexit\n')
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, b'', b''))
        first = self.bundle('first', ('first',))
        missing = dict(first, name='missing', path='missing-1.0.0',
                       commands=['missing'])
        path = self.catalog([first, missing])
        result = self.run_host('--no-mcp', '--catalog', str(path), data=(
            b'pkg load all\nexit\n'))
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn(b'load all stopped at missing\n', result.stderr)
        result = self.run_host('--no-mcp', '--catalog', str(path), data=(
            b'pkg load all\npkg loaded --json\nfirst\nexit\n'))
        self.assertEqual(result.returncode, 7, result.stderr)
        rows = result.stdout.splitlines()
        self.assertEqual([p['name'] for p in json.loads(rows[0])['packages']],
                         ['first'])
        self.assertEqual(rows[1:], [b'ran'])


if __name__ == '__main__':
    unittest.main()