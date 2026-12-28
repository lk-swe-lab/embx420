"""Run export with an instrumented DSO in a private catalog copy."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = Path(os.environ['AISHELL_TEST_CATALOG'])
with tempfile.TemporaryDirectory() as temporary:
    private = Path(temporary)
    catalog = private / 'catalog'
    shutil.copytree(source.parent, catalog)
    package = next(catalog.glob('export-*'))
    shutil.copy2(ROOT / 'build/export-module-asan.so',
                 package / 'lib/export.so')
    environment = dict(PATH='/usr/bin:/bin', LC_ALL='C',
                       HOME=str(private), TMPDIR=str(private),
                       ASAN_OPTIONS='detect_leaks=1',
                       AISHELL_TEST_CATALOG=str(catalog / 'catalog.json'),
                       AISHELL_EXPORT_TEST_PROGRAM=str(
                           ROOT / 'build/aishell-asan'))
    result = subprocess.run(['/usr/bin/python3', '-B', 'tests/test_export.py',
                             '-v'], cwd=ROOT, env=environment)
    raise SystemExit(result.returncode)
