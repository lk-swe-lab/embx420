# Owned native removal: laptop slice

This is a partial implementation of the approved package model. It is not the
complete all-command refactor and is not approved for live integration yet.

## Implemented behavior

- Public startup `--load NAME`, `--load all` and current `pkg load` acquire a
  separate owned managed copy before activating it. Blank startup imports none.
- Existing managed copies must have valid ownership evidence and the exact
  requested source bytes. Catalog and build output are never uninstall targets.
- Exact CLI removal deactivates that release, detaches its owned directory under
  the store lock, hides routes and records retirement at detach, then removes
  only proven owned files. A different selection is preserved.
- Code already mapped remains mapped until process exit. Removed paths, physical
  aliases and retired package/version identities cannot be reloaded in that
  process. `pkg install` refuses retired identities before staging or inspection.
  New-process explicit loading can reinstall a missing package.
- `pkg_native_install_owned_fd` publishes a stamped copy from a pinned trusted
  loads or selects. It does not use dummy CLI callbacks.
  Host callers use `host_pkg_install_owned_fd` to reject retired identities from
  the same validated record before store creation, staging or publication.
- `host_pkg_uninstall_exact` returns typed commit/cleanup truth for both inactive
  and deactivate policies. `PKG_REMOVE_COMMITTED_WITH_ERROR` distinguishes
  `cleanup_pending` from complete removal followed by a close failure.
  `restart_required` means this process cannot reuse a committed retired identity.

The internal `host_catalog_load` migration/fixture API still loads in place and
records catalog origin. Public acquisition no longer uses that API. Its original
provenance and source-sharing refusal tests remain in the focused suite.

## Remaining contract

Public pkg/exit/mcp interception has not been moved into removable packages.
Unified catalog/store/runtime inventory and MCP gating remain open. Executable
package manifests have not replaced `--external`. Full MCP/provider callback
leases, complete allocation/capacity faults and cross-process acceptance are not
complete. The remote upload adapter must explicitly adopt the new owned-FD API;
this slice does not add an MCP uninstall tool. No board acceptance is claimed.

Use only private HOME/store fixtures for deletion checks. Do not infer native
unloading from an absent owned file. No dlclose-based reclamation is added.
