# AiShell gold — isolated filesystem MCP candidate

This private review candidate starts from the current canonical gold source.
It does not replace the live gold directory or update the board service.
The original checkout is unchanged. No Git repository was created here.

## Build and run

```sh
make                 # build the host and 27 separate command packages
make aishell         # start with all 27 packages loaded
make aishell-blank   # start with no packages loaded
make test            # regression suite, including owned removal
```

From another directory, use `make -C /absolute/path/to/aishell-gold aishell`.
The `$ ` prompt accepts `pkg available`, `pkg loaded`, `pkg load hello`,
`hello --name learner`, and `exit`. EOF also exits. Activation is session-local; explicit loads acquire owned copies.
Only `@` calls the Codex helper. A real request needs Codex CLI 0.172.0 and
its own login; exact `yes` is required to run a proposal. Startup needs neither.
No provider authentication or remote model request was used for verification.

For `@` results, text is decoded and structured data uses indented JSON only
when both stdin and stdout are terminals. Structured data replaces duplicate
text; tool errors show their message. Text keeps line breaks; controls and
non-ASCII bytes are escaped. JSON strings use ASCII JSON escapes. The display
limit is 64 KiB plus a limit notice. An unsupported or invalid reply shows a
safe preview of at most 1024 source bytes and a warning. The tool status does
not change. Proposals and exact confirmation stay unchanged. Redirected output,
batch input, MCP protocol replies, and ordinary command output keep their bytes.

## Typed filesystem MCP tools

The ten selected filesystem packages have typed workspace interfaces.
`ls` keeps the existing MCP name `list_files`; the other nine keep their
command names. Normal startup and ordinary listeners stay read-only.
Only `--mcp-start-files RUN WORKSPACE` or `mcp start-files RUN WORKSPACE`
permits the four file-writing tools in an explicit owned 0700 demo workspace.
See [mapping, bounds and permission rules](docs/FILESYSTEM_MCP.md).
Run `make test-fs-tools` and `make sanitize-fs-tools` with an SDK interpreter
as described there. This candidate is not ARM or deployment acceptance.

## Read-only environment listing

Load the separate package with `pkg load env`, then use `env`, `env --json`,
or `env -h`. The command lists variables by unsigned-byte name order. It
splits at the first equals sign, keeps the first duplicate name, and ignores
entries without a name or equals sign. JSON has the shape `{"env":{"KEY":"VALUE"}}`
and rejects invalid UTF-8 before output. Plain output keeps original bytes.
Status is 0 on success, 1 on resource/output/encoding failure, and 2 on an
argument error. Assignments and command execution are not supported.
The command does not change variables, descriptors, or signal policy.
It has no worker export: host pipelines and shell redirection are rejected.
`make test-env` uses only private synthetic environments and also runs the
normal and ASan/UBSan module harness. Do not run listing tests on inherited
real environments: their output can contain secrets.

## Parent environment assignment

Load `pkg load export`, then use `export KEY=VALUE`, `export --json KEY=VALUE`
or `export -h`. The main-thread host service changes one parent value. Later
children inherit it; running children do not change. HOME, PATH and helper
settings can change later shell behavior. The helper environment stays clean.
See [export usage and limits](docs/EXPORT.md). `make test-export` and
`make sanitize-export` use private synthetic environments.

## Requirements and maintenance

Native Linux, C17 compiler (GCC 13 verified), GNU Make 4.3+, Python 3.9+,
BNFC 2.9.6.1, Bison, Flex, binutils, and OpenSSL development headers/libcrypto.
The copied PIC Argtable header/archive/license are in
`build/module-deps/argtable3`. See `DEPENDENCIES.md` for pins and limits.
The project uses system libc/OpenSSL; self-contained does not mean static libc,
a compiler/sysroot bundle, or a board deployment.

Edit `grammar/Grammar.cf`, not the generated parser in `build/bnfc`.
The parser is regenerated on a fresh build. Command definitions in `src/cmd_*.c`
produce the separate immutable catalog at `build/catalog-0.4.37`.
When package bytes change, use a new `CATALOG_VERSION` and output directory;
do not overwrite an old catalog. Use the same version override for launch/tests.
`make test` covers selection, controls, parser, helper validation and offline
proposal confirmation, with private fixtures. The full legacy command, native
package fault, sanitizer and deployment suites are not included or claimed.
For a fix outside this focused suite, bring its relevant original test/fixtures
into gold and add an explicit Make target before changing production code.

`SOURCE.json` maps copied bytes/modes to their exact live source baseline.
Only Makefile reduction and the documented test fixture adaptation differ.
`tests/test_gold.py`, this guide, and project instructions are new.
Course files, sidequests, wiki/data, logs, credentials, Git metadata, old build
outputs, and unfinished readonly/deployment/removal candidates were excluded.
This is a verified current baseline, not completion of future package/removal
work or the numbered fix queue. Remote add/remove on a board remains pending.

## Owned removal (human-approved laptop slice)

Explicit loads copy trusted catalog bytes into the managed HOME store. Use
`pkg remove ls 0.4.37` to hide the route and delete the exact owned release.
`pkg remove ls` only deactivates it and retains files. Native code stays mapped
until process exit. Reload or reinstall of the removed identity requires a new
process. A new `make aishell` explicitly loads all packages and can reinstall it;
`make aishell-blank` loads none. Changed or unowned files are refused. A late
cleanup error reports committed residue instead of claiming complete deletion.

When HOME is absent, explicit loading uses a fresh process-private 0700 store
under an absolute, no-symlink TMPDIR (or `/tmp` when TMPDIR is absent or empty).
It never sets HOME, changes environ, or looks up the account's real home.
An empty, relative, missing or unsafe HOME remains an error, not a fallback.
The pinned root is reused only inside its owning process. Normal exit removes
its contents with bounded no-follow traversal after checking endpoint identity;
a forked child cannot clean the parent's store. A crash, changed identity or
cleanup I/O failure can leave private residue. There is no ambient scavenger.
Linux `getrandom` supplies each new private name. Mappings stay until exit.

`make test-homeless-store`, `make sanitize-homeless-store` and
`make sanitize-env` cover the temporary store and unchanged listing assertions.
Empty-environ tests use a separately linked test-only TMPDIR lookup interposer
so filesystem I/O stays in TEST_TMPDIR without adding any observed variables.
The ordinary `build/aishell` contains no test interposer.

The original SOURCE.json is historical copied-input provenance, not a hash map
of this integrated tree. The integration receipt authenticates newer env, pretty
output and owned-removal composition. The all-command model, remote adapter,
board acceptance and numbered fix queue are not completed by this slice.
