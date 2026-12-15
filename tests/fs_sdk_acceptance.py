"""Summary: Call all ten real native tools with the standard MCP SDK.
Purpose: Check wire compatibility without a model or an existing endpoint.
"""
import asyncio
import base64
from importlib.metadata import version
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = Path(os.environ.get('AISHELL_TEST_PROGRAM', ROOT / 'build/aishell'))
CATALOG = Path(os.environ['AISHELL_TEST_CATALOG'])
NAMES = ('pwd', 'ls', 'cat', 'head', 'tail', 'stat',
         'mkdir', 'touch', 'cp', 'mv')


async def run():
    """Start a disposable endpoint and check each exact structured result."""
    with tempfile.TemporaryDirectory(prefix='sdk-') as tmp:
        base = Path(tmp)
        work = base / 'work'
        run_dir = base / 'run'
        home = base / 'home'
        for path in (work, run_dir, home):
            path.mkdir(mode=0o700)
        token = os.urandom(32)
        for name in ('server.token', 'relay.token'):
            path = run_dir / name
            path.write_bytes(token)
            path.chmod(0o600)
        data = b'first\n\x00\xfflast\n'
        (work / 'data').write_bytes(data)
        outside = base / 'private'
        outside.write_bytes(b'unchanged')
        before = outside.stat()
        env = {'HOME': str(home), 'PATH': '/nonexistent', 'TMPDIR': tmp,
               'LC_ALL': 'C'}
        for key in ('ASAN_OPTIONS', 'UBSAN_OPTIONS'):
            if key in os.environ:
                env[key] = os.environ[key]
        command = [str(PROGRAM), '--no-mcp', '--catalog', str(CATALOG)]
        for name in NAMES:
            command.extend(('--load', name))
        host = subprocess.Popen(command, env=env, cwd=base,
                                stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE)
        records = {}
        try:
            host.stdin.write(
                f'mcp start-files {run_dir} {work}\n'.encode())
            host.stdin.flush()
            deadline = time.monotonic() + 5
            while not (run_dir / 'mcp.sock').exists():
                assert host.poll() is None and time.monotonic() < deadline
                await asyncio.sleep(0.005)
            params = StdioServerParameters(
                command=sys.executable,
                args=['-B', str(ROOT / 'scripts/mcp_relay.py')],
                cwd=str(run_dir), env=env)
            async with stdio_client(params) as (read, write):
                async with ClientSession(read, write) as client:
                    await client.initialize()
                    tools = await client.list_tools()
                    actual = {t.name for t in tools.tools}
                    expected = set(NAMES) - {'ls'} | {'list_files', 'pkg_list'}
                    assert actual == expected, actual

                    async def call(name, args):
                        result = await client.call_tool(name, args)
                        assert not result.is_error, result
                        value = result.structured_content
                        assert isinstance(value, dict), result
                        records[name] = value
                        return value

                    assert await call('pwd', {}) == {
                        'path': '.', 'scope': 'workspace'}
                    rows = await call('list_files', {'path': '.'})
                    assert [r['name'] for r in rows['rows']] == ['data']
                    for name, args, expected_bytes in (
                            ('cat', {'path': 'data'}, data),
                            ('head', {'path': 'data', 'lines': 1}, b'first\n'),
                            ('tail', {'path': 'data', 'lines': 1},
                             b'\x00\xfflast\n')):
                        value = await call(name, args)
                        assert base64.b64decode(value['data']) == expected_bytes
                    metadata = await call('stat', {'path': 'data'})
                    assert metadata['size'] == len(data)
                    for name, args in (
                            ('mkdir', {'path': 'newdir'}),
                            ('touch', {'path': 'empty'}),
                            ('cp', {'path': 'data', 'destination': 'copy'}),
                            ('mv', {'path': 'copy', 'destination': 'moved'})):
                        assert await call(name, args) == {
                            'status': 'ok', 'committed': True}
                    assert (work / 'newdir').is_dir()
                    assert (work / 'empty').read_bytes() == b''
                    assert not (work / 'copy').exists()
                    assert (work / 'moved').read_bytes() == data
                    refusal = await client.call_tool(
                        'cp', {'path': 'data', 'destination': 'moved'})
                    assert refusal.is_error
                    assert not refusal.structured_content['committed']
                    for path in ('../private', str(outside)):
                        refusal = await client.call_tool('cat', {'path': path})
                        assert refusal.is_error
            assert outside.read_bytes() == b'unchanged'
            assert outside.stat().st_mtime_ns == before.st_mtime_ns
            assert outside.stat().st_ctime_ns == before.st_ctime_ns
        finally:
            host.stdin.close()
            host.stdin = None
            try:
                out, err = host.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                host.kill()
                out, err = host.communicate()
                raise AssertionError('host cleanup timed out')
            assert host.returncode == 0, (out, err)
            assert b'ERROR: AddressSanitizer' not in err, err
            assert b'runtime error:' not in err, err
            assert not (run_dir / 'mcp.sock').exists()
        print(json.dumps({'sdk': version('mcp'), 'count': len(records),
                          'tools': [tool.model_dump(by_alias=True)
                                    for tool in tools.tools],
                          'results': records}, sort_keys=True))
        assert len(records) == 10


if __name__ == '__main__':
    asyncio.run(asyncio.wait_for(run(), timeout=30))
