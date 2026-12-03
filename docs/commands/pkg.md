# pkg — trusted local shared-module packages

First enter `:load pkg` in the empty host. For one command, use
`./build/aishell --load pkg pkg ...`. Then use this grammar:

```text
pkg -h | --help
pkg list
pkg info NAME
pkg install [--] DIRECTORY
pkg use NAME VERSION
pkg remove NAME VERSION
pkg remove [--] NAME  (deactivate only)
```

## Example and lifecycle

Build and set `AISHELL_CATALOG` as shown in [host use](../HOST.md). Run
`./build/aishell --available-json` to find the `hello` entry. Below, replace
`DIRECTORY` with the absolute bundle path (the catalog file's directory plus
the entry's `path`), and `VERSION` with the entry's `version`.
Start `./build/aishell` and enter these lines in that **same running shell**:

```text
:load pkg
hello
pkg install DIRECTORY
hello --name learner
:load help
help hello
help --json
pkg remove hello
hello
pkg use hello VERSION
hello --name restored
:quit
```

The first and post-removal hello are unknown (127). Install publishes the new
command without rebuilding/restarting. Remove hides it, but keeps immutable
versions. Use reactivates that retained same version. For isolated HOME and
actual captured output, use the [catalog demo](../../demo/README.md).

- See the [native manifest and release version policy](../PACKAGES.md) for
  bundle fields, schema-2 and schema-3 validation, and compatible updates.
- Store: `$HOME/.mysh/pkgs/NAME-VERSION`; `.active/NAME` is a regular file with
  the exact version bytes (no newline). HOME must be absolute for pkg operations.
  Writes use the package lock and atomic selection rename. No standard-command
  replacement or overwriting an installed version directory.
- Install selects the new version and retains older ones. List/info mark every
  retained version `active` or `retained`; active means persisted selection.
  `pkg info NAME` also lists the paths owned by each installed version:
  `pkg.json` and the files listed in that manifest, relative to the package
  directory. This list does not verify that the version can be removed.
  `pkg use NAME VERSION` selects an installed retained version for rollback.
- If another version was already published in this process, selection persists
  but the old callbacks stay until restart; a diagnostic says restart required.
  Unversioned removal hides commands but keeps every installed version.

## Uninstall one version

Use `pkg remove NAME VERSION` in a fresh AiShell process to delete one inactive
version. If that version is active, use `pkg remove NAME` first to deactivate it,
or select the version you want to keep. Exact removal does not change selections.

Exact removal checks the installed manifest and the local ownership stamp made
by CLI install. It stops before deleting anything if a listed file is missing,
modified, replaced or linked, if it finds an unlisted entry, or if ownership or
selection is unclear. Versions without the current stamp are not eligible.
CLI install needs Linux user extended attributes and `openat2` (Linux 5.6+).
The v3 stamp covers files, directories, and the release root's readable
extended attributes (except the stamp itself). It checks current root metadata,
not its change history: stamping and renaming change the root ctime. Even a
same-byte rewrite of a payload file can make a version ineligible. Older stamps
do not authorize exact removal.

Cleanup checks identities through pinned directories without crossing mounts
or following symlinks. Linux cannot compare an inode and unlink its name in one
atomic operation. The store lock serializes cooperating package operations; it
does not protect against other writers running as the same user or as root.
Keep the store free of mounts and do not edit it outside package management.

Other installed versions, source bundles and the current catalog stay unchanged.
Do not point other catalogs into the managed store. If I/O fails after the release
leaves the installed inventory, the command reports any hidden cleanup directory.
It does not report success or retry deletion of that directory automatically.
- Builders do not increment versions. Existing generated outputs are immutable:
  identical bytes are a no-op; changed bytes require a new version/output root.

## Full-shell release

`make release-shell` creates `build/host-releases/aishell-0.3.0/` with no
command packages. `make catalog` builds a separate local collection. Pass its
catalog path to a copied host. See [host controls](../HOST.md).
Schema 3 packages store authoritative usage without a structured option grammar;
schema 2 retains its full metadata checks. Neither format makes native code safe.
The earlier module-bundled releases remain immutable historical artifacts.

## Trust and limits

All callbacks run sequentially in the parent. Install validation uses dlopen:
**native constructors may execute before ABI validation**. Only trusted local
code; no sandbox, signatures, downloads or dependency solver. Exact inventories
reject symlinks, hardlinks, special files and unlisted entries, but do not make
native code safe. Never modify mapped versions while sessions run.

A post-commit close failure returns 1 with `selection committed; close failed;
inspect pkg info before retry`, never a success line. Removal still hides
commands on unversioned deactivation. If only payload publication committed,
failure instead
reports `release retained; selection failed`. Inspect list/info before retrying.
Atomic visibility is not a crash-durable journal or repair facility.
Pkg statuses: 0 success, 1 state/validation/I/O failure, 2 syntax. Unknown shell
commands return 127. See [current redesign](../reports/so-redesign.md);
older packaging reports describe the superseded executable backend.
