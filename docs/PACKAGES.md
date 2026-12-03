# Native package manifest and release versions

## `pkg.json`

Put `pkg.json` at the root of the bundle. It is a JSON object with exactly
these eight required fields. Limits on decoded names, text, and paths are
in bytes.

| Field | Type | Rule |
| --- | --- | --- |
| `schema_version` | Integer | `2` or `3` for native shared-module packages. `1` identifies the legacy executable format, not a native package. |
| `name` | String | Package identifier, 1–63 bytes. Start with a lowercase ASCII letter. Use only lowercase ASCII letters, digits, and `-`. |
| `version` | String | `X.Y.Z`: three decimal components, each 0–65535, with no leading zeros except `0`. No signs or suffixes. |
| `description` | String | Nonempty package description, at most 256 bytes. No ASCII control characters or DEL. |
| `commands` | Array of strings | 1–16 command names. Use the `name` rules with a 60-byte limit. |
| `files` | Array of strings | 1–64 owned file paths. Include `lib/COMMAND.so` and `docs/COMMAND.md` for every command, `metadata/commands.json`, and any support files. Do not list `pkg.json` itself or any directory. |
| `docs` | Array of strings | Exactly one `docs/COMMAND.md` per command. Each path also appears in `files`. |
| `dependencies` | Array | Required and empty (`[]`). AiShell does not resolve package dependencies. |

Sort each of `commands`, `files`, and `docs` in ascending ASCII order with no
duplicates. File paths are relative to the bundle root, at most 255 bytes
long. Each `/`-separated component has 1–63 bytes. Start each component with
an ASCII letter, digit, or `_`. Use only ASCII letters, digits, `_`, `-`, and
`.` in a component. Do not use empty components, `.` or `..`, or a leading or
trailing `/`. A file path cannot also be a parent of another file path.

The bundle contains `pkg.json`, the listed regular files, and only the
directories needed for those files. Validation rejects symbolic links,
hard-linked files, special files, missing files, and extra entries.
Only load or install trusted native code. Validation is not a sandbox.

`make package-hello` generates a complete schema-2 manifest. The
[hello build recipe](../packages/hello-so/pkg.json) supplies the package name,
version, schema, dependencies, and any support files. The builder gets the
description and command inventory from the compiled command export. It also
generates the command payload paths, metadata, and Markdown. Do not install
the source recipe as a manifest.

`make catalog` generates schema-3 manifests with the same fields. The catalog
builder uses the compiled module descriptors for command names, summaries,
and help. It does not read C source; the module build records its input
library filenames separately.

## Package manifest, command metadata, and catalog

The three files have separate schemas:

| `pkg.json` schema | Command payload | `metadata/commands.json` schema | Catalog `:load` |
| --- | --- | --- | --- |
| `1` | `bin/COMMAND` | `1`, structured | No. Legacy executable backend only; native routes reject it. |
| `2` | `lib/COMMAND.so` | `1`, structured | No. |
| `3` | `lib/COMMAND.so` | `2`, usage only | Yes. |

`metadata/commands.json` has `schema_version`, `package`, `version`, and
`commands`. The `package` and `version` match the manifest's `name` and
`version`. Command records follow the manifest's command order. Each record
has `name`, `summary`, `long_help`, and `usage`. Structured records also have
`arguments` and `options`; usage-only records do not.

For native schemas 2 and 3, CLI `pkg install` inspects staged modules and
compares their exports with the stored command metadata before publication.
MCP `pkg_install` validates the bundle and publishes it without loading
modules, comparing exports, or selecting the release. MCP `pkg_activate`
checks the exports against the stored metadata when explicitly activating
an installed release. CLI `pkg use` and catalog `:load` also check the
exports on their respective routes.

Routes that inspect modules compare schema-2 metadata with the structured
export and reject a missing structured export. For schema 3, they compare
name, summary, help, and actual usage. JSON formatting and object key order
do not affect the comparison. Array order matters.

The collection index `catalog.json` has its own schema `1`. Its `packages`
array lists `name`, `version`, `description`, `path`, and `commands` for each
bundle. The path is `NAME-VERSION`, a bundle directory beside the catalog.
`:load` requires a schema-3 bundle and checks its name,
version, description, and command inventory against the catalog entry.

See the [schema validator](../src/pkg_schema.c),
[record reader](../src/pkg_store.c), and [catalog loader](../src/host_catalog.c).

## Package release version policy

Compare a new release with the last release of the same package. A compatible
release keeps existing documented command names and invocations working, with
the same documented defaults, output formats, and exit statuses. It also keeps
support for the hosts and loading routes the package promises to support.

| Change | Version rule and example |
| --- | --- |
| Compatible correction | Increment `Z`. Example: fix a diagnostic typo without changing the command contract: `1.4.2` → `1.4.3`. |
| Compatible addition | Increment `Y` and reset `Z` to zero. Example: add an optional flag without changing any existing invocation: `1.4.2` → `1.5.0`. A new command is compatible only if it does not conflict with names on supported configurations. |
| Breaking change at `1.0.0` or later | Increment `X` and reset `Y` and `Z` to zero. Example: remove an option, require a new operand, or change a documented default: `1.4.2` → `2.0.0`. |
| Breaking change before `1.0.0` | Keep `X` at zero, increment `Y`, and reset `Z` to zero. Example: rename an existing command: `0.4.2` → `0.5.0`. State the break in the release notes. |

A release that drops a promised host or load route is also breaking. For
example, adding a required host callback where older supported hosts do not
supply it is not a compatible addition. A size-checked optional callback
with a fallback can preserve compatibility.

Do not change a published bundle in place. Use a new package version and a
new output path when published bytes change, even for a docs-only correction.
Ordinary source edits do not require a version change until publication.
Builders do not choose the next version.

`X.Y.Z` is a release policy, not a loader compatibility test or a dependency
range. The package release version is separate from the package and metadata
schemas, the catalog index schema, the AiShell release version, and the
[module ABI](COMMAND_API.md#abi-v1). A valid version string does not make a
bundle loadable. The host still checks the format, module ABI and required
callbacks, metadata agreement, and command-name conflicts. The current
ABI-v1 host table requires the prefix through `inspect_command`; later
optional fields must be checked by size before use.
