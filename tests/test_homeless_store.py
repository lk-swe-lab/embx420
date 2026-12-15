"""HOME-less store filesystem/lifetime tests with no environment mutation."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class HomelessStoreTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        cls.program = Path(cls.build.name) / 'driver'
        wrappers = ('getenv', 'openat', 'fstat', 'fstatat', 'fchmod',
                    'mkdirat', 'getrandom', 'atexit')
        command = [os.environ.get('CC', 'cc'), '-std=c17', '-Wall', '-Wextra',
                   '-Werror', '-Isrc', 'tests/homeless_store_driver.c',
                   'src/pkg_fs.c', '-o', str(cls.program)]
        command += ['-Wl,--wrap=' + name for name in wrappers]
        command += shlex.split(os.environ.get('AISHELL_OBSERVATION_FLAGS', ''))
        subprocess.run(command, cwd=ROOT, check=True, capture_output=True)

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.parent = Path(self.temporary.name)

    def call(self, action='create', parent=None, environment=None):
        result = subprocess.run([str(self.program),
                                 str(self.parent if parent is None else parent),
                                 action], env={} if environment is None else
                                environment, capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.decode().strip()

    def test_private_root_cleanup_and_repeated_fd_lifetime(self):
        path = Path(self.call())
        self.assertEqual(path.parent, self.parent)
        self.assertFalse(path.exists())
        self.assertEqual(list(self.parent.iterdir()), [])

    def test_read_only_absence_creates_nothing(self):
        self.call('absent')
        self.assertEqual(list(self.parent.iterdir()), [])

    def test_fork_exit_does_not_clean_parent(self):
        self.call('fork')
        self.assertEqual(list(self.parent.iterdir()), [])

    def test_concurrent_stores_are_unique(self):
        children = [subprocess.Popen([str(self.program), str(self.parent),
                                      'hold'], env={}, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE) for _ in range(2)]
        try:
            paths = [Path(c.stdout.readline().decode().strip()) for c in children]
            self.assertNotEqual(paths[0], paths[1])
            self.assertTrue(all(p.is_dir() for p in paths))
            for child in children:
                _, error = child.communicate(b'x', timeout=5)
                self.assertEqual(child.returncode, 0, error)
            self.assertTrue(all(not p.exists() for p in paths))
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                    child.wait()

    def test_endpoint_replacement_is_never_cleaned(self):
        child = subprocess.Popen([str(self.program), str(self.parent), 'hold'],
                                 env={}, stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            path = Path(child.stdout.readline().decode().strip())
            moved = self.parent / 'retained-owned-root'
            path.rename(moved)
            path.mkdir(mode=0o700)
            sentinel = path / 'untouched'
            sentinel.write_text('keep')
            _, error = child.communicate(b'x', timeout=5)
            self.assertEqual(child.returncode, 0, error)
            self.assertEqual(sentinel.read_text(), 'keep')
            self.assertTrue((moved / 'payload/bytes').exists())
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()

    def test_invalid_home_does_not_fall_back(self):
        for home in ('', 'relative', str(self.parent / 'missing')):
            with self.subTest(home=home):
                self.call('invalid-home', environment={'HOME': home})
                self.assertEqual(list(self.parent.iterdir()), [])

    def test_unsafe_missing_or_long_temporary_parent_is_refused(self):
        alias = self.parent / 'alias'
        alias.symlink_to(self.parent, target_is_directory=True)
        for parent in (alias, self.parent / 'missing', 'relative', '/' + 'a'*4096):
            with self.subTest(parent=str(parent)):
                self.call('fail', parent=parent)
        self.assertEqual(list(self.parent.iterdir()), [alias])

    def test_creation_failure_rolls_back_without_leaking_fds(self):
        for fault in ('pin', 'stat', 'chmod', 'random', 'collision', 'exit'):
            with self.subTest(fault=fault):
                self.call('fail-' + fault)
                self.assertEqual(list(self.parent.iterdir()), [])

    def test_dual_observation_failure_never_guesses_ownership(self):
        self.call('fail-dual')
        remaining = list(self.parent.iterdir())
        self.assertEqual(len(remaining), 1)
        self.assertTrue(remaining[0].is_dir())
        self.assertEqual(list(remaining[0].iterdir()), [])


if __name__ == '__main__':
    unittest.main()
