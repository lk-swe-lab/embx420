# Tests

Run checks from the repository root. Use Linux and the dependencies listed
in the [build guide](development/dependencies.md).

```sh
make test
make test-remote-admin
make test-fs-tools
```

For focused checks, use `make test-env`, `make test-export`, and
`make test-module-observations`. Sanitizer targets include
`sanitize-export`, `sanitize-module-observations`, `sanitize-remote-admin`,
and `sanitize-fs-tools`. The filesystem SDK checks require a Python
interpreter with the MCP SDK; select it with `FS_SDK_PYTHON`.

Tests must use private HOME/TMPDIR fixtures and synthetic environments.
Do not list the real environment: it can contain secrets. Do not use a real
model provider to test local helper behavior. Keep a short private TMPDIR
for UNIX socket tests.

Catalogs are immutable. Use a fresh source copy or a new catalog version for
changed package bytes. Do not overwrite an existing catalog to make a test pass.
A laptop test does not prove ARM compatibility or board runtime behavior.
