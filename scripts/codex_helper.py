#!/usr/bin/python3 -I
"""
Read a user request and the list of available tools from AiShell. Send them
to Codex through its command-line program. Use the existing Codex login.
Check the suggested tool call and return it to AiShell as JSON. AiShell asks
the user to confirm before it calls the tool. This helper does not call tools.
"""

import io
import json
import os
import pwd
import re
import selectors
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def unique_object(pairs):
    """Reject duplicate JSON keys."""
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('duplicate key')
        result[key] = value
    return result


def decode(text):
    """Read JSON and reject duplicate keys."""
    return json.loads(text, object_pairs_hook=unique_object)


def property_value(prop, value):
    """Check only the explicit bounded string and integer schema subset."""
    if prop['type'] == 'string':
        if (not isinstance(value, str)
                or len(value) < prop.get('minLength', 0)
                or ('maxLength' in prop and len(value) > prop['maxLength'])):
            raise ValueError('argument string')
    elif prop['type'] == 'integer':
        if (type(value) is not int
                or ('minimum' in prop and value < prop['minimum'])
                or ('maximum' in prop and value > prop['maximum'])):
            raise ValueError('argument integer')
    else:
        raise ValueError('unsupported property')


def property_schema(prop):
    """Reject all unknown constraints, malformed bounds and bad defaults."""
    kind = prop['type']
    if kind == 'string':
        low, high = 'minLength', 'maxLength'
    elif kind == 'integer':
        low, high = 'minimum', 'maximum'
    else:
        raise ValueError('unsupported property')
    if set(prop) - {'type', 'description', 'default', low, high}:
        raise ValueError('unsupported constraint')
    for bound in (low, high):
        if bound in prop and (type(prop[bound]) is not int or
                              (kind == 'string' and prop[bound] < 0)):
            raise ValueError('invalid bound')
    if low in prop and high in prop and prop[low] > prop[high]:
        raise ValueError('invalid bounds')
    if 'default' in prop:
        property_value(prop, prop['default'])


def validate(proposal, catalog):
    """Check the suggested call against the exposed tool schema."""
    if not isinstance(proposal, dict) or set(proposal) != {'name', 'arguments'}:
        raise ValueError('proposal shape')
    tools = {tool['name']: tool for tool in catalog['tools']}
    schema = tools[proposal['name']]['inputSchema']
    args = proposal['arguments']
    if not isinstance(args, dict):
        raise ValueError('arguments shape')
    properties = schema.get('properties', {})
    if (set(args) - set(properties)
            or set(schema.get('required', [])) - set(args)):
        raise ValueError('argument keys')
    for name, value in args.items():
        property_schema(properties[name])
        property_value(properties[name], value)
    line = json.dumps(proposal, ensure_ascii=True, separators=(',', ':'))
    if len(line) > 4096:
        raise ValueError('proposal limit')
    return line


def inputs(argv, source):
    """Check the request and bounded tool catalog."""
    query, = argv
    if not 1 <= len(query.encode('utf-8')) <= 4096 or '\0' in query:
        raise ValueError('query limit')
    text = source.read(24577)
    if len(text.encode('utf-8')) > 24576:
        raise ValueError('catalog limit')
    catalog = decode(text)
    tools = catalog['tools']
    if not isinstance(tools, list) or not 1 <= len(tools) <= 64:
        raise ValueError('catalog shape')
    names = set()
    for tool in tools:
        name = tool['name']
        if name in names or not re.fullmatch(r'[a-zA-Z0-9_-]{1,64}', name):
            raise ValueError('catalog names')
        names.add(name)
        schema = tool['inputSchema']
        if (schema['type'] != 'object'
                or schema['additionalProperties'] is not False):
            raise ValueError('unsupported schema')
        if set(schema) - {'type', 'additionalProperties',
                          'properties', 'required'}:
            raise ValueError('unsupported constraint')
        for prop in schema.get('properties', {}).values():
            property_schema(prop)
    return query, catalog


def command(runtime):
    """Return the Codex command and its settings for a private directory."""
    # Disable model tools and exclude local project instructions.
    # The model must suggest a call, not execute a command.
    settings = {
        'model_catalog_json': str(
            Path(__file__).resolve().with_name('codex_model.json')),
        'web_search': 'disabled', 'project_doc_max_bytes': 0,
        'tools.update_plan.enabled': False,
        'tools.experimental_request_user_input.enabled': False,
        'agents.enabled': False, 'skills.bundled.enabled': False,
        'skills.include_instructions': False,
        'include_environment_context': False,
        'include_environment_context_time': False,
        'suppress_unstable_features_warning': True
    }
    for feature in (
        'shell_tool', 'shell_snapshot', 'shell_snapshot_v2',
        'hooks', 'plugins', 'apps', 'goals', 'view_image',
        'image_generation', 'browser_use', 'computer_use',
        'in_app_browser', 'in_app_chat', 'multi_agent',
        'multi_agent_v2', 'code_mode', 'code_mode_only',
        'memories', 'skill_search', 'tool_suggest',
        'workspace_dependencies', 'deferred_executor',
        'request_permissions_tool', 'token_budget',
        'current_time_reminder', 'sleep_tool',
        'send_message_to_user_async',
        'unbounded_connection_retries'
    ):
        settings['features.' + feature] = False

    settings['features.skip_host_skill_discovery'] = True
    settings['features.omit_skill_descriptions'] = True

    # Pass each setting as a separate argument. Do not use a shell command.
    args = [
        '/usr/local/bin/codex', 'exec', '--ignore-user-config',
        '--ignore-rules',
        '--ephemeral', '--skip-git-repo-check', '--sandbox',
        'read-only',
        '--json', '--color', 'never', '--strict-config',
        '-m', 'gpt-6.1-sol',
        '-C', str(runtime)
    ]

    for name, value in settings.items():
        args.extend(['-c', name + '=' + json.dumps(value)])

    return args


TIMEOUT = 90


def check_version():
    """Reject Codex versions and system settings that were not reviewed."""

    # The tool restrictions were checked with this exact CLI version.
    if any(Path(path).exists() for path in (
        '/etc/codex/config.toml', '/etc/codex/requirements.toml')
    ):
        raise ValueError('unreviewed managed Codex configuration')

    result = subprocess.run(
        ['/usr/local/bin/codex', '--version'],
        env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'},
        capture_output=True, timeout=3
    )

    if result.returncode or result.stdout.strip() != b'codex-cli 0.172.0':
        raise ValueError('unreviewed Codex version')


def request(query, catalog, runtime):
    """Send the request and tool list to Codex. Return its suggested call."""
    check_version()
    # Let Codex use its own login. Do not read or copy its login tokens.
    # Do not pass the caller's other environment variables to Codex.
    home = pwd.getpwuid(os.getuid()).pw_dir
    env = {
        'HOME': home,
        'PATH': '/usr/bin:/bin',
        'LC_ALL': 'C',
        'TMPDIR': str(runtime)
    }
    with tempfile.TemporaryFile(dir=runtime) as source:
        # Send only the request and tool list as variable model input.
        source.write(json.dumps({'query': query, 'catalog': catalog}).encode())
        source.seek(0)
        process = subprocess.Popen(
            command(runtime) + ['-'], stdin=source,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            cwd=runtime,
            env=env,
            close_fds=True
        )
        deadline = time.monotonic() + TIMEOUT
        data = bytearray()
        try:
            # Limit both the wait time and the number of output bytes.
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
            # Stop an unfinished child and collect its exit status.
            if process.poll() is None:
                process.kill()
            process.wait()
            process.stdout.close()
    messages = []
    complete = 0
    # Accept one answer from one completed turn. Reject tool calls and errors.
    for line in data.splitlines():
        event = decode(line)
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

    return decode(messages[0])


def run(argv, source, out, err, runtime, transport):
    """Check the input and suggested call. Write one JSON line on success."""
    try:
        query, catalog = inputs(argv, source)
        proposal = transport(query, catalog, runtime)
        out.write(validate(proposal, catalog) + '\n')
        return 0
    except Exception:
        # Do not include request data or login details in an error message.
        err.write('Codex helper: request or proposal rejected\n')
        return 1


if __name__ == '__main__':
    try:

        query, catalog = inputs(sys.argv[1:], sys.stdin)
        home = Path(pwd.getpwuid(os.getuid()).pw_dir)
        cache = home / '.cache' / 'aishell'

        # Reject symbolic links and directories that other users can change.
        for path in [*reversed(cache.parents), cache]:
            if path in (home / '.cache', cache):
                path.mkdir(mode=0o700, exist_ok=True)
            info = path.lstat()
            if (not stat.S_ISDIR(info.st_mode)
                    or info.st_uid not in (0, os.getuid())
                    or info.st_mode & 0o022):
                raise ValueError('unsafe runtime parent')

        if (cache.stat().st_uid != os.getuid()
                or stat.S_IMODE(cache.stat().st_mode) != 0o700):
            raise ValueError('private runtime root required')

        # Use a new private directory for each request. Remove it on exit.
        # This directory does not make the helper an operating-system sandbox.
        with tempfile.TemporaryDirectory(prefix='proposal-', dir=cache) as tmp:
            status = run(
                [query], io.StringIO(json.dumps(catalog)),
                sys.stdout,
                sys.stderr,
                Path(tmp),
                request
            )
    except Exception:
        sys.stderr.write('Codex helper: request or proposal rejected\n')
        status = 1
    raise SystemExit(status)
