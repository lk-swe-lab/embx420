#!/usr/bin/python3 -I
"""Laptop-only, single-proposal OpenAI helper. No command execution."""
import http.client
import json
import os
import re
import stat
import ssl
import pwd
import signal
import sys
from pathlib import Path


def request(key, payload):
    connection = http.client.HTTPSConnection('api.openai.com', timeout=20,
                                             context=ssl.create_default_context())
    try:
        connection.request('POST', '/v1/chat/completions',
                           body=json.dumps(payload).encode('utf-8'),
                           headers={'Authorization': 'Bearer ' + key,
                                    'Content-Type': 'application/json'})
        response = connection.getresponse()
        if response.status != 200:
            raise ValueError('provider failure')
        body = response.read(65537)
        if len(body) > 65536:
            raise ValueError('response limit')
        return decode(body)
    finally:
        connection.close()


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('duplicate key')
        result[key] = value
    return result


def decode(text):
    return json.loads(text, object_pairs_hook=unique_object)


def validate(proposal, catalog):
    if not isinstance(proposal, dict) or set(proposal) != {'name', 'arguments'}:
        raise ValueError('proposal shape')
    tools = {tool['name']: tool for tool in catalog['tools']}
    schema = tools[proposal['name']]['inputSchema']
    args = proposal['arguments']
    if not isinstance(args, dict):
        raise ValueError('arguments shape')
    properties = schema.get('properties', {})
    if set(args) - set(properties) or set(schema.get('required', [])) - set(args):
        raise ValueError('argument keys')
    for name, value in args.items():
        if properties[name]['type'] != 'string' or not isinstance(value, str):
            raise ValueError('argument type')
        if len(value) < properties[name].get('minLength', 0):
            raise ValueError('argument length')
    line = json.dumps(proposal, ensure_ascii=True, separators=(',', ':'))
    if len(line) > 4096:
        raise ValueError('proposal limit')
    return line


def private_read(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, 'r', encoding='utf-8') as stream:
        info = os.fstat(stream.fileno())
        parent = path.parent.stat()
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                or stat.S_IMODE(info.st_mode) != 0o600
                or parent.st_uid != os.getuid()
                or stat.S_IMODE(parent.st_mode) != 0o700):
            raise ValueError('private file required')
        text = stream.read(4097)
        if len(text) > 4096:
            raise ValueError('private input limit')
        return text


def inputs(argv, source):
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
        if schema['type'] != 'object' or schema['additionalProperties'] is not False:
            raise ValueError('unsupported schema')
        if set(schema) - {'type', 'additionalProperties', 'properties', 'required'}:
            raise ValueError('unsupported constraint')
        for prop in schema.get('properties', {}).values():
            if prop['type'] != 'string' or set(prop) - {'type', 'description', 'default', 'minLength'}:
                raise ValueError('unsupported property')
    return query, catalog


def run(argv, source, out, err, config, transport):
    try:
        query, catalog = inputs(argv, source)
        key = private_read(config / 'openai.key').strip()
        if not key or not key.isascii() or any(c.isspace() for c in key):
            raise ValueError('invalid credential')
        settings = ({'model': 'gpt-4.1-mini'} if not (config / 'openai.json').exists()
                    else decode(private_read(config / 'openai.json')))
        if set(settings) != {'model'} or not re.fullmatch(r'[a-zA-Z0-9._-]{1,80}', settings['model']):
            raise ValueError('invalid model config')
        payload = {'model': settings['model'], 'max_completion_tokens': 256,
                   'store': False, 'response_format': {'type': 'json_object'},
                   'messages': [{'role': 'system', 'content':
                                 'Return one JSON object with name and arguments. '
                                 'Choose only a tool in the catalog. Never shell text.'},
                                {'role': 'user', 'content': json.dumps(
                                    {'query': query, 'catalog': catalog})}]}
        response = transport(key, payload)
        choice, = response['choices']
        if choice['finish_reason'] != 'stop':
            raise ValueError('incomplete response')
        proposal = decode(choice['message']['content'])
        line = validate(proposal, catalog)
        out.write(line + '\n')
        return 0
    except Exception:
        err.write('OpenAI helper: request or proposal rejected\n')
        return 1


if __name__ == '__main__':
    signal.alarm(20)
    config = Path(pwd.getpwuid(os.getuid()).pw_dir) / '.config' / 'aishell'
    raise SystemExit(run(sys.argv[1:], sys.stdin, sys.stdout, sys.stderr,
                         config, request))
