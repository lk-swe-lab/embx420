# Typed filesystem MCP tools

This is an off-board review candidate. It does not update the Pico service.
Load packages explicitly. Discovery and calls require the current live package
route. Deactivation removes that route from MCP; retained native mappings do
not keep a tool callable. No CLI text, shell, arbitrary argv, PATH search, or
external process is used for these MCP operations.

## Operator permission

Normal startup, `--mcp-start RUN WORKSPACE`, and `mcp start RUN [WORKSPACE]`
remain read-only. No implicit workspace is selected. Package administration
remains a separate permission and does not grant filesystem writes.

For the dedicated demo workspace only, use either:

- `--mcp-start-files RUN WORKSPACE` at shell startup; or
- `mcp start-files RUN WORKSPACE` in the local shell.

Use the existing MCP private run-directory and credential setup. The write
workspace must be an explicitly selected, owned directory with mode 0700.
The listener still checks the peer UID and its private admission credential.
The grant is endpoint-wide, not a per-client account. Stop clears it.
Use the dedicated workspace without concurrent external writers. This is a
restricted tool interface, not protection against another process with the
same UID or a malicious native module.
`mcp status` identifies the workspace-write mode. The local proposal catalog
has the same file-tool policy, but still excludes package-admin tools.
A local proposal does nothing until the person confirms its exact call.

## Exact package-to-tool mapping

| Package | MCP tool | Inputs | Result or write rule |
| --- | --- | --- | --- |
| pwd | pwd | empty object | `path:".", scope:"workspace"`; not process cwd |
| ls | list_files | optional relative `path`, default `.` | visible sorted rows |
| cat | cat | required relative `path` | exact base64 bytes |
| head | head | `path`, optional `lines`, default 10 | first LF-delimited lines |
| tail | tail | `path`, optional `lines`, default 10 | last LF-delimited lines |
| stat | stat | required relative `path` | pinned type, size, mode, mtime |
| mkdir | mkdir | required child `path` | exclusive new directory, mode <=0700 |
| touch | touch | required child `path` | exclusive empty file, mode <=0600 |
| cp | cp | source `path`, child `destination` | copy bytes and permission bits |
| mv | mv | child `path`, child `destination` | same-workspace no-replace rename |

These are ten filesystem tools. The existing `pkg_list` tool is separate.
`list_files` keeps its existing name; there is no duplicate `ls` alias.
No extra flags, recursive operations, force, stdin, or destination-directory
interpretation are available through these schemas. CLI contracts are unchanged.
`touch` explicitly refuses existing files instead of updating their timestamps.

## Bounds and filesystem rules

- Inputs and successful structured results have closed JSON schemas. Unknown
  input fields and wrong types are rejected.
  Relative read paths have a 1024-byte host limit. No absolute path or parent
  component is accepted. Write destinations, and `mv` sources, are one ordinary
  root child, at most 255 bytes; nested write paths are deliberately unsupported.
- Byte reads and copies accept one single-link regular file of at most 4096
  bytes, plus a one-byte excess probe. A larger input is rejected, not truncated,
  even for a short `head` or `tail` request. Byte results always use base64;
  NUL and non-UTF-8 bytes are not converted. LF terminators remain exact.
- Line counts are decimal JSON integer tokens from 0 through 256. The default
  is 10. Fraction, exponent, string, and boolean count tokens are rejected.
- Reads pin with `openat2` beneath the workspace, without links, magic links,
  or mount crossings. Regular bytes are reopened only from that retained
  descriptor, never from the caller's pathname. Final `stat` symlinks can be
  inspected as links; their referents are not accessed. Devices, FIFOs and
  sockets cannot become byte inputs. Regular hard-link aliases are refused.
- The retained `list_files` package provider examines at most 256 entries,
  including filtered entries, and reports an error rather than partial rows.
  It uses the same complete-path openat2 policy, fresh directory cursors and
  dirfd-relative metadata.
- New files and directories use exclusive kernel creation with inherited
  umask restrictions; the callbacks do not change the process umask. Copy fills and
  syncs an anonymous `O_TMPFILE`, then publishes it with exclusive `linkat`.
  No named partial copy is exposed and no unowned path is deleted on failure.
  Copy preserves permission bits 0777 only, not ownership, ACLs or timestamps.
- `mv` uses `renameat2(RENAME_NOREPLACE)`, never a check followed by replacing
  `rename`, and never a copy/delete fallback. Source regular-file identity is
  checked before and after rename. The operation is entry-based, not an atomic
  compare-and-rename against an inode. Concurrent same-UID source substitution
  is outside this contract; a detected post-commit mismatch is reported with
  `committed:true`, without deleting or rolling back someone else's entry.
- Root identity is the pinned directory, not its current pathname. Replacing
  the selected root's name does not redirect calls to the replacement.
- Missing kernel or filesystem support fails closed. No weaker fallback is
  used for `openat2`, anonymous copy publication, or no-replace rename.
- I/O retries are bounded to eight EINTR retries. Frame and reply limits remain
  4096 and 24576 bytes. Transport framing/admission deadlines remain in force;
  native regular-file kernel I/O cannot promise a hard wall-clock cancellation
  deadline. Tests place independent deadlines around calls and fault fixtures.

Write results contain `status` and `committed`. `exists` means a no-replace
refusal; other filesystem failures currently use `io_error`. Failure sets
`isError:true`. A close or verification failure after publication keeps
`committed:true`. Read failures return a tool error and no partial data.

## Source boundary and verification

`fs_tool_abi.h` defines one separate, versioned opt-in package export.
`module_entry.c` exports it only for the nine selected new providers. The
required host/module ABI prefix and `cmd_spec_t` are unchanged. `ls` retains
its existing typed list export. `module_runtime.c` matches each optional
provider with the exact visible registered command pointer before use.
`host_mcp.c` contains the explicit name allowlist and schema/result adapters;
command effects remain in the actual `cmd_*.c` package callbacks. Legacy stdio
callbacks and worker descriptor redirection are not used. The path policy
uses the existing pinned-root helpers and the no-follow `openat2` pattern
already present in `pkg_native.c`. Native modules remain trusted, not sandboxed.

Run `make test-fs-tools` for native calls, schema checks, old-host guard pages,
exact exports, isolation and normal/ASan/UBSan callback faults. Run
`make sanitize-fs-tools FS_SDK_PYTHON=/absolute/python-with-mcp` for a sanitized
host and all ten instrumented providers, including standard MCP SDK calls.
The SDK acceptance driver is `tests/fs_sdk_acceptance.py`; SDK 2.3.0 was used.
`make test test-remote-admin` retains the existing gold regressions.

Fresh ARM compilation, target primitive probes, independent review and board
acceptance remain separate gates. Old ARM DSOs cannot provide the new exports.
The earlier ARM admin chmod compatibility refusal is not changed by this work.
