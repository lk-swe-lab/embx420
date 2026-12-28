# AiShell

One C shell host with explicitly loaded command packages and an optional MCP
service. The model client runs on the laptop, not on the Pico.

## Build and run

Install the [dependencies](docs/development/dependencies.md), then run:

```sh
make
make aishell         # load all packages
make aishell-blank   # start without packages
make test
```

The prompt is `$ `. Use `pkg available`, `pkg loaded`, `pkg load hello`,
`hello --name learner`, and `exit`. Use `@` for a model proposal; it requires
separate client authentication and exact `yes` before a tool call.

## Project layout

- `src/`: host, package callbacks, and ABI headers.
- `grammar/`: BNFC shell grammar.
- `packages/`: package input fixtures.
- `scripts/`: build and laptop helper tools.
- `tests/`: regression tests and fault fixtures.
- `docs/`: guides, board notes, and clearly marked history.
- `build/`: local dependencies and generated outputs; not published.

Start with the [documentation index](docs/README.md).
Use branches for experiments; do not create parallel project directories.

## Limits

Native package removal hides routes and removes proven owned files. It does
not unload retained code. Reuse of a removed identity needs a fresh process.
Pico connection, deployment, and runtime checks are separate from laptop tests.
No board acceptance is claimed by this cleanup.
