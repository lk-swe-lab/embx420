# Remote owned package admin candidate

Status: New adapter rebase for independent review. Not integrated.

## Baseline and scope

The baseline is the current `aishell-gold` source snapshot, not an old core
candidate. The human approved owned removal and the HOME-less private store.
Their gold integration receipt is `home-less-owned-admwb7uv` in the active
profile's `integration-receipts` directory. The earlier model core review
refused. It was not retried, rerouted, or reported as ACCEPT.

Only the remote adapter, its test targets, and its tests change. The current
export ABI, HOME-less store, environment handling, and package core stay
unchanged. The separate ARM upload compatibility candidate is not included.

## Interface

An admitted admin peer can call `pkg_uninstall` with exactly two required
string fields: `name` and `version`. The adapter calls
`host_pkg_uninstall_exact(request, PKG_REMOVE_INACTIVE)`. A selected package
returns `active` without a change. Deactivate it first. Removal does not unload
native mappings. The upload installer calls `host_pkg_install_owned_fd`.
Install copies owned bytes but does not activate or select the package.

The uninstall result has `status`, `committed`, `cleanup_pending`, and
`restart_required`. These fields come from the typed core result. `isError`
is false only for `ok`. Status labels are `ok`, `invalid_request`, `not_found`,
`active`, `rejected`, `io_error`, and `committed_with_error`. Local paths and
private diagnostics are not sent to the peer.

A committed result has `restart_required:true`. Removal is already committed;
a fresh process is needed to reuse that retired identity. This initial demo
does not implement dynamic native generation replacement. A committed error
with `cleanup_pending:true` means private detached residue remains. False
means cleanup completed but a later close failed. Repeated removal must not
adopt residue. Removal does not need an upload approval digest. Installation
still needs the exact locally approved digest and bounded file inventory.

Ordinary MCP and local `@` discovery do not expose admin operations. Existing
authentication, one-peer admission, upload bounds, digest trust and explicit
activation stay in force. There is no generic remote filesystem operation.
Native code can run only after explicit activation.

## Verification

The two original acceptance checks first failed on a newly built current-gold
native host: the remote install had no ownership stamp, and the admin catalog
had no exact uninstall tool. The checks use only private test-created HOMEs.

Candidate commands, not live-gold instructions:

```
make test-remote-admin sanitize-remote-admin CATALOG_VERSION=0.4.35 CC=gcc-13
```

Use a short private scratch TMPDIR. Each target runs 17 cases. The tests cover
real upload, owned inactive install, activation, tool call, active refusal,
deactivation, removal of bytes and routes, reconnect, same-process retired
identity refusal, and fresh-process persistence. Further cases cover wrong
identity, unowned or changed files, digest mismatch, ordinary admin hiding,
one-peer admission, no-digest removal, detach refusal, committed cleanup
residue, post-cleanup close failure, install close failure, and lost replies.

The remote sanitizer hosts instrument all linked project C sources and BNFC
parser objects with ASan/UBSan. Argtable, OpenSSL, libc, and catalog DSOs are
not instrumented. Fault builds use the real transaction with syscall wrappers.
The normal and sanitizer targets declare their native fixture and compiler
shim dependencies. The combined `make test` and owned, HOME-less, environment,
export, and module-observation sanitizer targets also pass. PEP 8 checks pass
for all four remote Python test files. The local `@` helper receives the real
runtime catalog; the cycle test checks that admin names are absent there.
Detailed commands, exits, source hashes, modes, patch replay and raw logs are
in the external candidate receipt.

Retained setup failures: the first remote sanitizer target used a parser
object rule that did not exist. The final remote-only sanitizer rule builds
and links instrumented parser objects. The first combined run selected a new
catalog version, but nested launch tests used Make's default version and met
the copied immutable catalog. The copied catalog was preserved outside the
test tree; the unchanged combined tests pass with a fresh default-version
catalog. An installed formatter also lacked `lib2to3`; layout-only fixes and
the installed pure-Python checker completed without a package installation.

## Open gates

Independent adapter review and any live integration remain separate gates.
Native tests do not prove Pico acceptance. The held ARM upload compatibility
provider refusal remains held for separate human review. ARM `renameat2`
and locale support remain independent gates. No board, USB, SSH, network,
provider, credential, router, service, commit, push, or live-gold change is part
of this candidate. No dynamic generation or export/unset queue work is included.
