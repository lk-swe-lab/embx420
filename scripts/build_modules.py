"""Build hidden command modules from their cmd_spec definitions."""
import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import stat

from build_package import no_links

ROOT = Path(__file__).resolve().parents[1]
CATALOG_ONLY = {'echo', 'socket-ping', 'env', 'export'}


def specifications(*, include_catalog_only=False):
    """Find command definitions without copies of CLI metadata."""
    for source in sorted((ROOT / 'src').glob('cmd_*.c')):
        text = source.read_text()
        match = re.search(r'cmd_spec_t\s+(\w+)\s*=\s*\{\s*'
                          r'(?:\.name\s*=\s*)?"([a-z0-9-]+)"', text)
        if match and (include_catalog_only or
                      match.group(2) not in CATALOG_ONLY):
            yield source, match.group(1), match.group(2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--hello', action='store_true')
    mode.add_argument('--catalog-only', action='store_true')
    parser.add_argument('--output', type=Path, default=ROOT / 'build/modules')
    args = parser.parse_args()
    specs = [(source, spec, name) for source, spec, name in
             specifications(include_catalog_only=args.catalog_only)
             if (name in CATALOG_ONLY) == args.catalog_only
             and (name == 'hello') == args.hello]
    expected = {name + '.so' for _, _, name in specs}
    no_links(args.output)
    args.output.mkdir(parents=True, exist_ok=True)
    # Reject old command names and unsafe output before the compiler runs.
    # Do not remove unknown files.
    for path in args.output.iterdir():
        info = path.lstat()
        if (path.name not in expected | {'.stamp'} or
                not stat.S_ISREG(info.st_mode) or info.st_nlink != 1):
            raise ValueError('unexpected module output: ' + str(path))
    cc = shlex.split(os.environ.get('CC', 'cc'))
    cpp = shlex.split(os.environ.get('CPPFLAGS', ''))
    include = shlex.split(os.environ.get(
        'ARGTABLE3_CPPFLAGS', '-Ibuild/module-deps/argtable3/include'))
    libs = shlex.split(os.environ.get(
        'ARGTABLE3_LDLIBS',
        '-Lbuild/module-deps/argtable3/lib -largtable3 -lm'))
    flags = shlex.split(os.environ.get(
        'CFLAGS', '-std=c17 -Wall -Wextra -g -O0'))
    linker = shlex.split(os.environ.get('LDFLAGS', ''))
    for source, spec, name in specs:
        inputs = [source, ROOT / 'src/cmd_lines.c']
        defines = []
        if name in ('pwd', 'cat', 'head', 'tail', 'stat',
                    'mkdir', 'touch', 'cp', 'mv'):
            defines += ['-DMODULE_FS_TOOL=cmd_' + name + '_fs_tool']
            inputs.append(ROOT / 'src/fs_tool_io.c')
        if name == 'cat':
            defines += ['-DMODULE_EXECUTION=cmd_cat_worker']
        if name == 'echo':
            defines += ['-DMODULE_EXECUTION=cmd_echo_worker']
        if name == 'ls':
            defines += ['-DMODULE_LIST_FILES']
        if name == 'hello':
            defines += ['-DHELLO_MCP_TOOL']
        if name in ('hello', 'ls', 'stat', 'cat'):
            inputs.append(ROOT / 'src/cmd_metadata.c')
        if name in ('help', 'exit', 'pkg', 'export'):
            defines += ['-DMODULE_BIND=' + name + '_bind']
        if name == 'pkg':
            inputs = [source, ROOT / 'src/module_pkg.c',
                      ROOT / 'src/cmd_metadata.c', ROOT / 'src/module_usage.c',
                      *[ROOT / ('src/' + p + '.c')
                        for p in ('pkg_store', 'pkg_fs', 'pkg_json',
                                  'pkg_schema', 'pkg_inventory', 'pkg_list',
                                  'pkg_native',
                                  'pkg_selection_core')]]
            defines += ['-DMODULE_REFRESH=pkg_refresh',
                        '-DAISHELL_NATIVE_PACKAGE']
        if name == 'traverse':
            inputs = [source, ROOT / 'src/traverse.c']
        thread_flags = ['-pthread'] if name == 'echo' else []
        extra_libs = ['-lcrypto'] if name == 'pkg' else []
        command = [*cc, *cpp, *include, *flags, *thread_flags, '-fPIC',
                   '-fvisibility=hidden',
                   '-ffunction-sections', '-fdata-sections', '-shared',
                   '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', *linker,
                   '-DMODULE_HEADER="' + source.with_suffix('.h').name + '"',
                   '-DMODULE_SPEC=' + spec, *defines, '-Isrc',
                   str(ROOT / 'src/module_entry.c'), *map(str, inputs),
                   *libs, *extra_libs, '-o', str(args.output / (name + '.so'))]
        print(' '.join(command), flush=True)
        subprocess.run(command, cwd=ROOT, check=True)
    if not args.hello and not args.catalog_only:
        # Record compiler output for the catalog builder, not command metadata.
        (args.output / '.stamp').write_text(''.join(
            filename + '\n' for filename in sorted(expected)),
            encoding='ascii')


if __name__ == '__main__':
    main()
