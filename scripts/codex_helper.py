#!/usr/bin/python3 -I
"""Ask Codex for one typed proposal, never dispatch a tool."""
import importlib.util
import json
import io
import stat
import sys
import os
import pwd
import selectors
import subprocess
import tempfile
import time
from pathlib import Path

_SPEC = importlib.util.spec_from_file_location(
    'aishell_proposal', Path(__file__).resolve().with_name('openai_helper.py'))
_COMMON = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(_COMMON)


def command(runtime):
    settings = {
        'model_catalog_json': str(Path(__file__).resolve().with_name('codex_model.json')),
        'web_search': 'disabled', 'project_doc_max_bytes': 0,
        'tools.update_plan.enabled': False, 'tools.experimental_request_user_input.enabled': False,
        'agents.enabled': False, 'skills.bundled.enabled': False,
        'skills.include_instructions': False,
        'include_environment_context': False, 'include_environment_context_time': False,
        'suppress_unstable_features_warning': True,
    }
    for feature in ('shell_tool', 'shell_snapshot', 'shell_snapshot_v2', 'hooks',
                    'plugins', 'apps', 'goals', 'view_image', 'image_generation',
                    'browser_use', 'computer_use', 'in_app_browser', 'in_app_chat',
                    'multi_agent', 'multi_agent_v2', 'code_mode', 'code_mode_only',
                    'memories', 'skill_search', 'tool_suggest', 'workspace_dependencies',
                    'deferred_executor', 'request_permissions_tool', 'token_budget',
                    'current_time_reminder', 'sleep_tool', 'send_message_to_user_async',
                    'unbounded_connection_retries'):
        settings['features.' + feature] = False
    settings['features.skip_host_skill_discovery'] = True
    settings['features.omit_skill_descriptions'] = True
    args = ['/usr/local/bin/codex', 'exec', '--ignore-user-config', '--ignore-rules',
            '--ephemeral', '--skip-git-repo-check', '--sandbox', 'read-only',
            '--json', '--color', 'never', '--strict-config', '-m', 'gpt-6.1-sol',
            '-C', str(runtime)]
    for name, value in settings.items():
        args.extend(['-c', name + '=' + json.dumps(value)])
    return args


TIMEOUT = 90


def check_version():
    if any(Path(path).exists() for path in ('/etc/codex/config.toml',
                                           '/etc/codex/requirements.toml')):
        raise ValueError('unreviewed managed Codex configuration')
    result = subprocess.run(['/usr/local/bin/codex', '--version'],
                            env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'},
                            capture_output=True, timeout=3)
    if result.returncode or result.stdout.strip() != b'codex-cli 0.172.0':
        raise ValueError('unreviewed Codex version')


def request(query, catalog, runtime):
    check_version()
    home = pwd.getpwuid(os.getuid()).pw_dir
    env = {'HOME': home, 'PATH': '/usr/bin:/bin', 'LC_ALL': 'C',
           'TMPDIR': str(runtime)}
    with tempfile.TemporaryFile(dir=runtime) as source:
        source.write(json.dumps({'query': query, 'catalog': catalog}).encode())
        source.seek(0)
        process = subprocess.Popen(command(runtime) + ['-'], stdin=source,
                                   stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                   cwd=runtime, env=env, close_fds=True)
        deadline = time.monotonic() + TIMEOUT
        data = bytearray()
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(process.stdout, selectors.EVENT_READ)
                while True:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not selector.select(remaining):
                        raise TimeoutError('Codex deadline')
                    chunk = os.read(process.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    data.extend(chunk)
                    if len(data) > 65536:
                        raise ValueError('Codex output limit')
            if process.wait(timeout=max(0.001, deadline - time.monotonic())):
                raise ValueError('Codex failed')
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()
            process.stdout.close()
    messages = []
    complete = 0
    for line in data.splitlines():
        event = _COMMON.decode(line)
        kind = event['type']
        if kind == 'turn.completed':
            complete += 1
        elif kind == 'item.completed':
            item = event['item']
            if item['type'] == 'agent_message':
                messages.append(item['text'])
            elif item['type'] != 'reasoning':
                raise ValueError('unexpected Codex item')
        elif kind not in {'thread.started', 'turn.started'}:
            raise ValueError('unexpected Codex event')
    if complete != 1 or len(messages) != 1:
        raise ValueError('incomplete Codex result')
    return _COMMON.decode(messages[0])


def run(argv, source, out, err, runtime, transport):
    try:
        query, catalog = _COMMON.inputs(argv, source)
        proposal = transport(query, catalog, runtime)
        out.write(_COMMON.validate(proposal, catalog) + '\n')
        return 0
    except Exception:
        err.write('Codex helper: request or proposal rejected\n')
        return 1


if __name__ == '__main__':
    try:
        query, catalog = _COMMON.inputs(sys.argv[1:], sys.stdin)
        home = Path(pwd.getpwuid(os.getuid()).pw_dir)
        cache = home / '.cache' / 'aishell'
        for path in [*reversed(cache.parents), cache]:
            if path in (home / '.cache', cache):
                path.mkdir(mode=0o700, exist_ok=True)
            info = path.lstat()
            if (not stat.S_ISDIR(info.st_mode) or info.st_uid not in (0, os.getuid())
                    or info.st_mode & 0o022):
                raise ValueError('unsafe runtime parent')
        if cache.stat().st_uid != os.getuid() or stat.S_IMODE(cache.stat().st_mode) != 0o700:
            raise ValueError('private runtime root required')
        with tempfile.TemporaryDirectory(prefix='proposal-', dir=cache) as tmp:
            status = run([query], io.StringIO(json.dumps(catalog)), sys.stdout,
                         sys.stderr, Path(tmp), request)
    except Exception:
        sys.stderr.write('Codex helper: request or proposal rejected\n')
        status = 1
    raise SystemExit(status)
