"""Summary: Run the real package fault harness in disposable directories.
Purpose: Keep normal and sanitizer errors separate and deadline bounded.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
for name in ('fs-tool-fault', 'fs-tool-fault-asan'):
    with tempfile.TemporaryDirectory(prefix='ff-') as tmp:
        env = {'PATH': '/nonexistent', 'TMPDIR': tmp,
               'ASAN_OPTIONS': 'detect_leaks=1:halt_on_error=1',
               'UBSAN_OPTIONS': 'halt_on_error=1'}
        result = subprocess.run([str(ROOT / 'build' / name), tmp], env=env,
                                capture_output=True, timeout=10)
        assert result.returncode == 0, (name, result.stdout, result.stderr)
        assert result.stdout == b'' and result.stderr == b'', result
        print(name + ': bounded I/O, publication and commit faults passed')
