import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build/week3"
OPERANDS = ["", "two words", "|", r"\x"]


class Week3(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.cwd = Path(temp.name).resolve()
        (self.cwd / "child").mkdir()
        (self.cwd / "home").mkdir()
        self.env = {"HOME": str(self.cwd / "home"), "PATH": str(self.cwd),
                    "LC_ALL": "C"}

    def invoke(self, name, args=(), script=b"", *, probe=False):
        binary = BUILD / ("probe/mysh" if probe else "mysh")
        if name != "mysh":
            alias = self.cwd / name
            alias.symlink_to(binary)
            binary = alias
        return subprocess.run([binary, *args], input=script, cwd=self.cwd,
                              env=self.env, capture_output=True, timeout=5)

    def check_result(self, result, status, stdout):
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (status, stdout, b""))

    def test_basename_preserves_full_argv0_and_operands(self):
        expected = [str(self.cwd / "argv-probe"), *OPERANDS]
        output = b"5\0" + b"\0".join(map(os.fsencode, expected)) + b"\0"
        self.check_result(self.invoke("argv-probe", OPERANDS, probe=True),
                          7, output)

    def test_explicit_command_shifts_only_the_program_argument(self):
        expected = ["argv-probe", *OPERANDS]
        output = b"5\0" + b"\0".join(map(os.fsencode, expected)) + b"\0"
        self.check_result(self.invoke("mysh", expected, probe=True), 7, output)

    def test_loop_scans_words_and_preserves_callback_status(self):
        line = b"\targv-probe  one\ttwo\r\n \n"
        self.check_result(self.invoke("mysh", script=line, probe=True),
                          7, b"3\0argv-probe\0one\0two\0")

    def test_loop_accepts_exact_byte_and_word_limits(self):
        words = b"argv-probe" + b" x" * 63
        line = words.ljust(4096, b" ") + b"\n"
        expected = b"64\0argv-probe\0" + b"x\0" * 63
        self.check_result(self.invoke("mysh", script=line, probe=True),
                          7, expected)

    def test_cd_changes_cwd_for_next_builtin(self):
        self.check_result(self.invoke("mysh", script=b"cd child\npwd"),
                          0, os.fsencode(self.cwd / "child") + b"\n")

    def test_basename_pwd_accepts_command_options(self):
        self.check_result(self.invoke("pwd", ["-P"]),
                          0, os.fsencode(self.cwd) + b"\n")

    def test_unknown_does_not_search_path(self):
        impostor = self.cwd / "not-linked"
        impostor.write_bytes(b"#!/bin/sh\nprintf unexpected; exit 42\n")
        impostor.chmod(0o700)
        result = self.invoke("mysh", ["not-linked"])
        self.assertEqual((result.returncode, result.stdout), (127, b""))
        self.assertIn(b"not-linked", result.stderr)

    def test_unsupported_and_overlong_lines_do_not_dispatch_prefix(self):
        for suffix in (b"| pwd", b"> file", b"&", b";", b"\0pwd",
                       b"'", b"\\", b" " * 4096, b" x" * 64):
            with self.subTest(suffix=suffix[:20]):
                line = b"cd child " + suffix
                result = self.invoke("mysh", script=line)
                self.assertEqual((result.returncode, result.stdout), (2, b""))
                self.assertIn(b"mysh:", result.stderr)
                result = self.invoke("mysh", script=line + b"\npwd\n")
                self.assertEqual((result.returncode, result.stdout),
                                 (0, os.fsencode(self.cwd) + b"\n"))
                self.assertIn(b"mysh:", result.stderr)
                self.assertFalse((self.cwd / "file").exists())

    def test_release_links_only_milestone_route(self):
        path = BUILD / "mysh"
        symbols = subprocess.check_output(["nm", "-a", path], text=True)
        dynamic = subprocess.check_output(["readelf", "-d", path], text=True)
        self.assertIn("cmd_cd_spec", symbols)
        self.assertIn("cmd_pwd_spec", symbols)
        self.assertIn("cmd_echo_spec", symbols)
        self.assertNotRegex(symbols, r"week3_probe|psInput|yyparse|grammar_"
                                  r"|host_pipeline|module_runtime|\bdlopen\b"
                                  r"|\b(?:v?fork|system|popen|clone\w*|exec\w*|"
                                  r"posix_spawn\w*|wait\w*)@")
        self.assertEqual(re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic),
                         ["libc.so.6"])


if __name__ == "__main__":
    unittest.main()
