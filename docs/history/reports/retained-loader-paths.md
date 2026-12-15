# Retained loader-path prerequisite

This candidate is NOT the approved owned-package refactor. It is one small
prerequisite for that work. Do not integrate it as completed package removal.

The runtime now keeps an owned copy of each successful `dlopen` input path.
A missing entry or rejected descriptor stays in this inventory. Publication is
not required. Aliases of one retained handle have separate path records.
Repeated inspection of one spelling does not consume another record. The
runtime reserves path storage before calling the loader and refuses a new path
when its 2048-record limit is full. The existing handle-retention rule stays.

Internal readers can count records, borrow a path and its base/worker ABI
validation flag, or check an exact path spelling. Read them only at a quiescent
host boundary. A valid flag does not mean package metadata is valid, selected,
owned, active, or published. Unlinking a file does not remove its path record or
unload its retained code. The module ABI and public host table do not change.

These records are NOT physical payload identities. They do not resolve aliases,
bind a package/version/origin, detect replacement bytes, or block retired paths.
They must not be used alone to authorize deletion or same-process reinstallation.
All existing exact-removal refusals remain. Startup loading still reads catalog
packages in place in this prerequisite slice.

Unversioned `pkg remove NAME` can now hide a live catalog-origin route. This
operation does not create HOME store directories or alter catalog files. If an
installed selection exists, it is cleared under the existing lock before hiding
the route. Unsafe selection state rejects the change. The loaded/help views and
callback-backed tool discovery stop exposing that
route. Its native handle remains pinned, so an explicit later load can restore
it. Installed-origin deactivation still uses the existing locked transaction.
This does not remove host-intercepted pkg/exit/mcp names; that work remains open.

Run `make test-module-observations sanitize-module-observations`. The test uses
private DSOs and files. It checks successful and rejected inspections, owned
path strings, repeated lookup, alias records, retained callbacks after unlink,
worker mutation exclusion, and the record limit before the next loader call.
Sanitizer flags apply to both runtime and private DSOs.

Remaining approved work: stable all-observation identity and retirement;
transactional startup copies and owned removal; unified CLI/MCP inventory;
real pkg and mcp command dispatch, removable exit, capability preflight;
manifest-backed external routes; self-removal/recovery and callback leases;
complete failure/ownership/compatibility tests and independent review.
