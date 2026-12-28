"""Summary: Instrument real filesystem DSOs and exercise the native host.
Purpose: Keep sanitizer package fixtures separate from immutable catalogs.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG'])
SELECTED = {'pwd', 'ls', 'cat', 'head', 'tail', 'stat', 'mkdir', 'touch',
            'cp', 'mv'}


def execute(args, env):
    """Record exact argv and require successful real execution."""
    print(json.dumps({'argv': list(map(str, args))}), flush=True)
    subprocess.run(list(map(str, args)), cwd=ROOT, env=env,
                   check=True, timeout=180)


with tempfile.TemporaryDirectory(prefix='fs-asan-', dir=ROOT / 'build') as tmp:
    base = Path(tmp)
    modules = base / 'modules'
    catalog = base / 'catalog'
    env = {key: os.environ[key] for key in
           ('PATH', 'TMPDIR', 'CC', 'CFLAGS', 'ARGTABLE3_CPPFLAGS',
            'ARGTABLE3_LDLIBS') if key in os.environ}
    env['CFLAGS'] = env.get('CFLAGS', '-std=c17 -Wall -Wextra') + (
        ' -fsanitize=address,undefined -fno-omit-frame-pointer')
    execute(['/usr/bin/python3', '-B', ROOT / 'scripts/build_modules.py',
             '--output', modules], env)
    shutil.copytree(CATALOG.parent, catalog)
    receipt = {}
    for row in json.loads(CATALOG.read_bytes())['packages']:
        name = row['name']
        if name not in SELECTED:
            continue
        output = catalog / row['path'] / 'lib' / (name + '.so')
        output.unlink()
        shutil.copy2(modules / (name + '.so'), output)
        receipt[name] = hashlib.sha256(output.read_bytes()).hexdigest()
    assert len(receipt) == 10
    print(json.dumps({'instrumented_providers': receipt}), flush=True)
    env.update({
        'AISHELL_TEST_CATALOG': str(catalog / 'catalog.json'),
        'AISHELL_TEST_PROGRAM': str(ROOT / 'build/aishell-remote-asan'),
        'AISHELL_FS_GUARD_PROGRAM': str(ROOT / 'build/fs-abi-guard-asan'),
        'AISHELL_FS_OPEN_FAULT_PROGRAM': str(
            ROOT / 'build/aishell-fs-open-fault-asan'),
        'ASAN_OPTIONS': 'detect_leaks=1:halt_on_error=1',
        'UBSAN_OPTIONS': 'halt_on_error=1'})
    execute(['/usr/bin/python3', '-B', ROOT / 'tests/test_fs_tools.py', '-v'],
            env)
    execute([os.environ['FS_SDK_PYTHON'], '-B',
             ROOT / 'tests/fs_sdk_acceptance.py'], env)
