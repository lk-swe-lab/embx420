"""Build local ARM host, C relay and ten filesystem providers; never deploy.
Dependencies are explicit. Generate build/bnfc parser sources with native
make all first.
"""
import argparse
import json
from pathlib import Path
import subprocess

COMMANDS = [
    ('host', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-D_GNU_SOURCE', '-mcpu=cortex-a7', '-mfpu=neon-vfpv4',
        '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-DAISHELL_NO_NL', '-DAISHELL_MAIN_BNFC', '-Ibuild/bnfc',
        '-I{overlay}', '-I{openssl}/include', '-I{argtable_include}',
        '-ffunction-sections', '-fdata-sections',
        '-Wl,--gc-sections,-z,noexecstack', '-fvisibility=hidden', '-pthread',
        'src/main.c', 'src/shell.c', 'src/shell_input.c',
        'src/module_runtime.c', 'src/host_catalog.c', 'src/module_usage.c',
        'src/pkg_store.c', 'src/pkg_fs.c', 'src/pkg_json.c',
        'src/pkg_schema.c', 'src/host_pkg_list.c', 'src/pkg_inventory.c',
        'src/pkg_list.c', 'src/host_pipeline.c', 'src/host_execute.c',
        'src/host_mcp_transport.c', 'src/host_mcp.c', 'src/host_upload.c',
        'src/host_pkg_selection.c', 'src/pkg_selection_core.c',
        'src/pkg_native.c', 'src/cmd_metadata.c', 'src/host_nl.c',
        'src/host_environment.c', 'build/bnfc/Absyn.c', 'build/bnfc/Lexer.c',
        'build/bnfc/Parser.c', '-ldl', '-L{openssl}/lib',
        '-Wl,-rpath-link,{toolchain}/arm-rockchip830-linux-uclibcgnueabihf/'
        'sysroot/lib', '-lcrypto', '{argtable_library}', '-lm', '-o',
        '{output}/aishell']),
    ('relay', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-I{overlay}', '-std=c17', '-O2', '-Wall', '-Wextra', '-Werror',
        '-Wl,-z,noexecstack', 'src/mcp_relay.c', '-o', '{output}/mcp-relay']),
    ('cat', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_cat.h"', '-DMODULE_SPEC=cmd_cat_spec',
        '-DMODULE_FS_TOOL=cmd_cat_fs_tool',
        '-DMODULE_EXECUTION=cmd_cat_worker', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_cat.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{root}/src/cmd_metadata.c', '{argtable_library}', '-lm', '-o',
        '{output}/modules/cat.so']),
    ('cp', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_cp.h"', '-DMODULE_SPEC=cmd_cp_spec',
        '-DMODULE_FS_TOOL=cmd_cp_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_cp.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/cp.so']),
    ('head', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_head.h"', '-DMODULE_SPEC=cmd_head_spec',
        '-DMODULE_FS_TOOL=cmd_head_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_head.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/head.so']),
    ('ls', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_ls.h"', '-DMODULE_SPEC=cmd_ls_spec',
        '-DMODULE_LIST_FILES', '-Isrc', '{root}/src/module_entry.c',
        '{root}/src/cmd_ls.c', '{root}/src/cmd_lines.c',
        '{root}/src/cmd_metadata.c', '{argtable_library}', '-lm', '-o',
        '{output}/modules/ls.so']),
    ('mkdir', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_mkdir.h"', '-DMODULE_SPEC=cmd_mkdir_spec',
        '-DMODULE_FS_TOOL=cmd_mkdir_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_mkdir.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/mkdir.so']),
    ('mv', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_mv.h"', '-DMODULE_SPEC=cmd_mv_spec',
        '-DMODULE_FS_TOOL=cmd_mv_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_mv.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/mv.so']),
    ('pwd', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_pwd.h"', '-DMODULE_SPEC=cmd_pwd_spec',
        '-DMODULE_FS_TOOL=cmd_pwd_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_pwd.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/pwd.so']),
    ('stat', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_stat.h"', '-DMODULE_SPEC=cmd_stat_spec',
        '-DMODULE_FS_TOOL=cmd_stat_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_stat.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{root}/src/cmd_metadata.c', '{argtable_library}', '-lm', '-o',
        '{output}/modules/stat.so']),
    ('tail', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_tail.h"', '-DMODULE_SPEC=cmd_tail_spec',
        '-DMODULE_FS_TOOL=cmd_tail_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_tail.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/tail.so']),
    ('touch', [
        '{toolchain}/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc',
        '-I{overlay}', '-D_GNU_SOURCE', '-I{argtable_include}',
        '-mcpu=cortex-a7', '-mfpu=neon-vfpv4', '-mfloat-abi=hard',
        '--sysroot={toolchain}/arm-rockchip830-linux-uclibcgnueabihf/sysroot',
        '-std=c17', '-O2', '-g', '-Wall', '-Wextra', '-Wpedantic',
        '-Wformat=2', '-Wshadow', '-Wconversion', '-Wstrict-prototypes',
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types', '-Werror=return-type',
        '-fPIC', '-fvisibility=hidden', '-ffunction-sections',
        '-fdata-sections', '-shared',
        '-Wl,-z,defs,--exclude-libs,ALL,--gc-sections', '-Wl,-z,noexecstack',
        '-DMODULE_HEADER="cmd_touch.h"', '-DMODULE_SPEC=cmd_touch_spec',
        '-DMODULE_FS_TOOL=cmd_touch_fs_tool', '-Isrc',
        '{root}/src/module_entry.c', '{root}/src/cmd_touch.c',
        '{root}/src/cmd_lines.c', '{root}/src/fs_tool_io.c',
        '{argtable_library}', '-lm', '-o', '{output}/modules/touch.so'])]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('toolchain', 'overlay', 'openssl', 'argtable-include',
                 'argtable-library', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    values = {k: str(v.resolve()) for k, v in vars(args).items()}
    values['root'] = str(root)
    output = args.output.resolve()
    (output / 'modules').mkdir(parents=True, exist_ok=True)
    strip = str(args.toolchain.resolve() /
                'bin/arm-rockchip830-linux-uclibcgnueabihf-strip')
    receipt = []
    for name, template in COMMANDS:
        argv = [word.format(**values) for word in template]
        print(json.dumps({'name': name, 'argv': argv}), flush=True)
        subprocess.run(argv, cwd=root, check=True)
        artifact = Path(argv[-1])
        subprocess.run([strip, '--strip-unneeded', str(artifact)], check=True)
        artifact.chmod(0o644 if artifact.suffix == '.so' else 0o755)
        receipt.append({'name': name, 'argv': argv, 'exit': 0,
                        'strip_exit': 0})
    (output / 'build-commands.json').write_text(
        json.dumps(receipt, indent=2) + '\n')


if __name__ == '__main__':
    main()
