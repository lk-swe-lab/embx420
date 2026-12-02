# Empty host and selected packages

`make` builds only `build/aishell`. It does not build or load command packages.
`make catalog` separately builds the local package collection.

## Human use

From the repository root, build the host and catalog, then start:

```sh
make
make catalog
export AISHELL_CATALOG="$(make -s catalog-path)"
./build/aishell
```

Interactive startup lists available packages, not loaded commands.
Use these host controls:

- `:available` — list available packages.
- `:load NAME` — validate and load one local package.
- `:load all` — load every package in catalog order.
- `:loaded` — list loaded packages.
- `:quit` — leave with the last command status.

For example: `:load hello`, then `hello --name learner`.
Load `help` before using `help`; load `cd` before using `cd`.
These controls are host operations, not command implementations.
`:load all` stops at the first error and names the failed package.
Earlier loads remain available. An empty catalog needs no action.

## Agent use

```sh
./build/aishell --available-json
./build/aishell --load pwd --load help --loaded-json
./build/aishell --load pwd pwd
```

Use `--catalog FILE` or `AISHELL_CATALOG` for a separate local catalog.
The default path is `catalog/catalog.json` beside the executable.
No default catalog means an empty available list. No downloads occur.
JSON and scripted use have no startup banner. Use `--help` for host options.

With `AISHELL_CATALOG` set as above, query command help as follows:

```sh
./build/aishell --load ls ls --help-json
```

`hello`, `ls`, `stat`, and `cat` accept `--help-json` and `--help-md` as sole
arguments. The flags print help without doing the command's usual operation.
JSON describes one command and its arguments and options. Markdown gives usage
and option help. The package catalog format did not change.

## Loading is not installation

`:load` reads a bundle in place. It does not copy files or persist selection.
Each new process starts empty, even if HOME has installed packages.
To install a retained copy, first load `pkg`, then use `pkg install DIRECTORY`.
In this host, pkg activates only packages explicitly requested in this process.
Keep mapped bundle files unchanged until the process exits.

Catalog reading does not load libraries. Selecting a package does: native
constructors can run before ABI checks. Only select trusted code. No sandbox.
Schema 3 stores authoritative name, help, and usage, not invented option grammar.
Schema 2 keeps its full structured-metadata checks.

## Build, release, and compatibility

`make test-host` checks catalog selection and separate artifacts.
The catalog output/version can be set with `CATALOG_OUTPUT` and `CATALOG_VERSION`.
Use the same overrides with `make -s catalog-path` to print its absolute path.
Use a new output directory and version when bundle bytes change. Never replace
mapped packages. The preliminary `build/catalog` is preserved, not overwritten.
`make release-shell` creates `build/host-releases/aishell-0.3.0/` with no packages.
Copy the catalog separately and pass its path. Host releases are immutable.

`build/main` is now a separate legacy eager-loading host, not an aishell alias.
It remains for old regression tests. The pipe sidequest retains its existing
module startup. Neither is the new empty-host distribution.
## Foreground pipelines

Select native `cat`, then use `cat FILE | cat`. Cat stages run as pthreads in
this process. Other current modules retain sequential main-thread execution.
They cannot use pipelines. The legacy executable and sidequests do not opt in.

Register external tools before the command with repeatable host options:

```sh
./build/aishell --catalog "$AISHELL_CATALOG" --load cat \
  --external copy=/usr/bin/cat --external first=/usr/bin/head
```

In that session, use `cat FILE | copy | first -n 5`.
An external stage uses `posix_spawn` with its selected absolute path and argv.
There is no PATH search, sibling fallback, or host-generated shell string.
External names cannot collide with loaded modules or colon controls. Later
internal loads cannot replace an external name. Selection is session-local.
Native code and external tools are trusted, not sandboxed.

Pipelines use real pipes. All stages start before the host waits. The final
stage supplies the status. INT/QUIT cancellation returns 130/131. Setup errors
return 1, syntax/state/legacy errors return 2, and unknown names return 127.
Worker callback results outside 0–255 become 1, never a legacy retry.
Every name and state/legacy restriction is checked before stage effects.
Native argument preparation also precedes launch. Quotes and escapes keep
literal operator bytes. The input loop reads one byte at a time. Command-line
argv is not reparsed as shell source; enter pipelines in the command loop.
Cat preparation writes best-effort diagnostics to nonblocking pipes or devices.
It does not wait for stderr or write parse errors to regular files. An argument
error still returns status 2 before any stage starts.

Limits: 32 stages, 256 arguments per stage, 65536 bytes per input line.
The host discards the rest of an overlong line and reads the next command.
No redirection, background execution, variables, or full job control is added.
While a command owns stdin, new input is command data, not a host control.

INT/QUIT stay blocked during construction and are consumed by the controller.
Workers use a sticky token and wake descriptor, never `pthread_cancel`.
The controller joins each worker and reaps each direct child exactly once.
The new host resets inherited SIGCHLD ignore so it can collect child status.
After cancellation, children get the signal, then KILL after 250 ms if needed.
No controller closes a worker's stage descriptor. Registry changes and status
mutation are blocked until joins finish. Module handles remain mapped.

Workers need Linux procfs for private standard pipe/device descriptions.
An inherited standard stream with the wrong access mode fails worker setup.
The host does not redirect descriptors or change flags. Regular file duplicates
share the original offsets.
Socket-backed standard streams cannot be reopened; worker setup fails safely.
Cancellation is cooperative. It cannot force trusted code to return, nor place
a hard time bound on kernel-blocked regular-file I/O. Legacy callbacks retain
their old signal behavior. This is not descendant-process job control.

## Local MCP service (Linux laptop)

The service starts off. In the shell loop, use `:mcp start RUN_DIR [WORKSPACE]`,
`:mcp status`, or `:mcp stop`. These controls cannot run in a pipeline or a
one-shot command. Quit or close shell input to stop the service. After an
abrupt exit, use a new run directory; start never replaces an existing entry.

Omit `WORKSPACE` to start without one. If given, use an existing readable
directory with no symbolic links in its path. At startup the service checks
that neither `WORKSPACE` nor `RUN_DIR` contains the other in the visible
directory tree. The check also rejects equal directories. It does not detect
all bind-mount aliases or recheck the relationship after a rename. Keep the two
trees separate while the service is on.
The service holds the opened directory read-only until stop or exit. Changing
the shell directory does not change the workspace.

Use a short, existing mode-0700 directory owned by your non-root account.
Create two mode-0600 regular files, `server.token` and `relay.token`, with
identical 32 random bytes. Use a fresh secret for each run directory. Do not
print it or pass it as an argument. AiShell binds `mcp.sock` in this directory.
Run the fixed relay as an MCP stdio server, with `RUN_DIR` as its working
directory and an absolute path to the script:

```sh
/usr/bin/python3 -I /absolute/path/to/scripts/mcp_relay.py
```

The relay takes no arguments. The private socket checks the peer UID and
credential before sending any MCP bytes. The relay keeps this exchange off
stdio. This does not isolate other processes with the same account. No TCP.

The protocol version is `2025-11-25`. `pkg_list` is read-only. To use
`list_files`, select a workspace and run `:load ls` with a compatible package.
Run tool discovery again after loading. `list_files` lists one directory in the
workspace, omits hidden names, and does not open file contents. The path is
relative to the workspace and defaults to `.`. The scan counts at most 256
entries, including hidden and dot entries, plus one check for excess. A scan
or reply limit error returns no rows.

With a compatible package, `:load hello` exposes `hello` on the next
discovery request. Its optional `name` string comes from the same Argtable
definition as CLI help. CLI and MCP use the same greeting function.
Only this opt-in command uses the generated schema in this version.

One peer and one pending reply are allowed. LF ends each frame; the payload
limit is 4 KiB and the reply limit is 24 KiB including LF. Admission, MCP
initialization, partial frames and pending writes have three-second limits.
The shell serves MCP between foreground commands, including while waiting for
more input. A foreground command or a blocked filesystem call can delay the
service; these limits do not interrupt that work.

Run `make test-mcp-transport` for the local suite. With SDK 2.0.0 already
installed, run `make test-mcp-sdk MCP_PYTHON=/path/to/python`. No test installs
the SDK or changes client configuration.
