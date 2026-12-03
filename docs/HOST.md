# Empty host and selected packages

`make` builds `build/aishell` with the generated BNFC parser. Building it
requires GNU Make 4.3 or later, BNFC 2.9.6.1, Bison, Flex, and Python 3.
It does not build or load command packages. `make catalog` builds the local
package collection separately.

The main parser accepts foreground commands and pipelines, with quotes and
escapes, `<` for standard input, and `>` for standard output. It does not
expand `$` or backquotes. Unquoted `&` and `;` are syntax errors. One-shot
arguments are already split and bypass the parser.
`build/main` still uses the legacy parser.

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
Use `cat < 'input file'` to read a regular file on standard input. Put one
`< FILE` after the arguments of a worker or registered external command.
In a pipeline, use it only on the first stage. Host controls and legacy
callbacks do not support `<`. Redirection uses Linux procfs and rejects
missing or non-regular input before any stage runs. The shell continues to
read commands from its original standard input.
Use `echo hello > 'output file'` after loading `echo`. Put one `> FILE`
after the arguments of a worker or registered external command. In a
pipeline, use it only on the final stage. Host controls and legacy callbacks
do not support `>`. Do not put both `<` and `>` on the same stage.
`>` creates a missing regular file (mode 0666 subject to umask) or truncates
an existing one in place. It follows symlinks to existing regular files.
Dangling symlinks, directories, FIFOs, and other special files fail before
any stage starts. Only the selected stage's stdout goes to the file.

Register `delay=/usr/bin/sleep` and enter `delay 1 &` in the shell loop to
start a finite external job without waiting. Background stdin is `/dev/null`.
Stdout and stderr remain inherited. The shell sends best-effort `started`
and `done` notices to stderr with the same child PID. `done` includes the
exit status (or 128 plus the signal number). The shell checks for completion
while it waits for input. A completion does not change the last command status.
The shell does not wait for a notice to be written. It can drop or truncate
notices on pipes, terminals, and sockets that cannot accept them immediately.
It skips notices on other sinks, including regular files. This does not
change child output or whether the shell collects a child.

There are 16 background slots. If all are in use, another launch fails
without starting a child. On EOF or `:quit`, the shell stops MCP, then waits
for any remaining direct children and tries to report their status. Use
finite commands: there is no shutdown time limit. Background pipelines,
redirections, native
commands, and terminal job control are not supported. `&` is local shell
syntax only. Append redirection (`>>`) and variables are not supported.
Without `<`, while a foreground command owns stdin, new input is command
data, not a host control.

INT/QUIT stay blocked during construction and are consumed by the controller.
Workers use a sticky token and wake descriptor, never `pthread_cancel`.
The controller joins each worker and reaps each direct child exactly once.
The new host resets inherited SIGCHLD ignore so it can collect child status.
After cancellation, children get the signal, then KILL after 250 ms if needed.
No controller closes a worker's stage descriptor. Registry changes and status
mutation are blocked until joins finish. Module handles remain mapped.

Workers need Linux procfs for private standard pipe/device descriptions.
An inherited standard stream with the wrong access mode fails worker setup.
The host does not replace its own standard descriptors or change their flags.
Duplicates of inherited regular files share the original offsets.
Socket-backed standard streams cannot be reopened; worker setup fails safely.
Cancellation is cooperative. It cannot force trusted code to return, nor place
a hard time bound on kernel-blocked regular-file I/O. Legacy callbacks retain
their old signal behavior. This is not descendant-process job control.

## Local MCP service (Linux laptop)

AiShell starts the private MCP service when it enters the shell loop.
It uses a new mode-0700 run directory under `TMPDIR`, or under `HOME` if
`TMPDIR` is unset or empty. Use an absolute path with no symbolic links.
The parent must be owned by you or root. A group-writable or public
parent must have its sticky bit set. Do not print the relay credential.
Use `:mcp endpoint` to get the run directory for the relay.

Use `--no-mcp` to skip automatic start. The service does not start for
root, one-shot commands, or information flags. If startup fails, AiShell
reports the error and keeps the command loop available.
Use `:mcp status` to check the service. Use `:mcp stop`, quit, or close
shell input to remove the automatic endpoint. An abrupt exit can leave
an old private directory. The next shell uses a different directory.

For manual start, use `:mcp start RUN_DIR [WORKSPACE]` with the service
off. MCP controls cannot run in a pipeline or a one-shot command.

Omit `WORKSPACE` to start without one. If given, use an existing readable
directory with no symbolic links in its path. At startup the service checks
that neither `WORKSPACE` nor `RUN_DIR` contains the other in the visible
directory tree. The check also rejects equal directories. It does not detect
all bind-mount aliases or recheck the relationship after a rename. Keep the two
trees separate while the service is on.
The service holds the opened directory read-only until stop or exit. Changing
the shell directory does not change the workspace.

For manual start, use an existing mode-0700 directory that you own.
Create two mode-0600 regular files, `server.token` and `relay.token`, with
identical 32 random bytes. Use a fresh secret for each run directory. Do not
print it or pass it as an argument. AiShell binds `mcp.sock` in this directory.
For either method, set the relay's working directory to the run
directory. Use an absolute path to the script:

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

### Package administration

The automatic listener and `:mcp start` do not allow package changes.
To opt in, stop the listener and use `:mcp start-admin RUN_DIR [WORKSPACE]`.
Use a private run directory and fresh credential as above. Every peer that
passes the UID and credential checks on this listener has package admin
access. `:mcp status` shows `mcp: on (package admin)`. Stop the listener to
revoke that access. Use it only with trusted peers and installed packages:
activation can execute native constructors. There is no sandbox.

Admin peers can call `pkg_activate` and `pkg_deactivate`. Both take only
`name` and `version` strings. Activation selects an installed release and
makes its CLI commands available. Existing MCP tool exposure rules still
apply. Deactivation clears the matching selection and hides its routes. It
does not delete package files or unload native code. Use `tools/list` again
on the same connection; AiShell does not send tool-list change notifications.

Results include `status`, `committed`, and `restart_required`. A replacement
that needs a restart returns `restart_required` without committing. If the
result says `committed_with_error`, the change took effect despite a cleanup
error. Inspect the state before retrying a call with an uncertain outcome.

With a compatible package, `:load hello` exposes `hello` on the next
discovery request. Its optional `name` string comes from the same Argtable
definition as CLI help. CLI and MCP use the same greeting function.
Only this opt-in command uses the generated schema in this version.

One peer and one pending reply are allowed. LF ends each frame; the payload
limit is 4 KiB and the reply limit is 24 KiB including LF.
Use `:mcp timeout` to show the transport timeout. Its default is 3000 ms.
With the service off, use `:mcp timeout MS` to set it (decimal 1–3000).
For example, start with `--no-mcp`, enter `:mcp timeout 500`, then use
`:mcp start RUN_DIR [WORKSPACE]`. The setting stays in this shell across
stop and start. A new shell uses the default.

The timeout applies separately to admission, MCP initialization, a partial
frame, and a pending reply. It does not expire an initialized idle peer.
The shell serves MCP between foreground commands, including while waiting for
more input. A foreground command or a blocked filesystem call can delay the
service; this timeout does not interrupt that work.

The service reports start, successful peer admission, session readiness,
peer closure with a reason, and stop on standard error. These diagnostics
omit tokens, peer details, paths, and request or reply data. They are best
effort: events can be dropped if standard error is full, unavailable, or
cannot accept a nonblocking write. In particular, direct file redirection
requires filesystem support for nonblocking writes; use a pipe to a log
collector otherwise.

Run `make test-mcp-transport` for the local suite. With SDK 2.0.0 already
installed, run `make test-mcp-sdk MCP_PYTHON=/path/to/python`. No test installs
the SDK or changes client configuration.

## Trusted package upload over MCP

The laptop host links OpenSSL `libcrypto` for streaming SHA-256. The legacy
shell and C relay do not link it. Board compatibility is not verified.

Use an owner-only run directory with `:mcp start-admin DIR`. Before start,
put the trusted bundle digest in `DIR/upload.sha256` as 64 lowercase hex
characters plus LF, mode 0600. Read-only and unapproved admin listeners
have no upload tools. Stop and start to change the approval. Approve only
native code you trust; the digest is not a signature or a sandbox.
Keep the run directory outside `$HOME/.mysh/pkgs`. If the host cannot
verify this separation, it does not enable uploads.

Hash the bundle files in ascending ASCII path order. For each file, hash the
relative path, LF, decimal byte size, LF, and the raw file bytes, in that
order. Include `pkg.json` and exactly the files it owns. No archive, links,
absolute paths, or empty files. At most 16 files and 2 MiB in total. Paths
have at most 128 bytes and four components. MCP frames still have a 4096-byte
limit; declarations must fit one frame.

- `pkg_upload_begin(files)` takes ordered `{path, size}` entries and returns
  `upload_id`. Only one upload can be staged per listener.
- `pkg_upload_chunk(upload_id, file_id, offset, data)` appends 1–1024 bytes
  of lowercase hex data. File IDs are zero-based inventory indices. Send
  every file in order with exact byte offsets; repeated offsets are rejected.
- `pkg_upload_finish(upload_id)` checks the digest and native bundle data.
  It does not run code or write to the package store. Only `bin/<command>`
  files listed in the approved native manifest get mode 0700. Other files
  keep mode 0600. The peer does not send modes.
- `pkg_install(upload_id)` consumes a finished upload. It publishes an
  immutable retained release, not a selection or route. Check `committed`
  even if the reply reports an error. Do not replay an ambiguous call;
  reconnect and check `pkg_list`. Explicit `pkg_activate` can run trusted
  native constructors before its ABI checks; neither upload nor install does.
- `pkg_upload_abort(upload_id)` discards staging. Disconnect, orderly stop,
  or the 60-second absolute upload deadline also discards it. A failed begin
  removes its stage only if the host can verify its identity. After a crash,
  no upload resumes. With the old host stopped, inspect and remove any stale
  socket or `.mcp-upload` from the private run directory before reuse.

The store, run directory, and approval are under the local owner's control.
The service does not protect against changes by that same OS user.
