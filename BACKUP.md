# Integrated laptop `@` source backup

This branch is a curated, buildable source snapshot, not a copy of the laptop's
working directory. It preserves the integrated host, grammar, package manifests,
build scripts, laptop proposal helpers, and tests. The eleven integrated feature
inputs are byte-identical to the delivered laptop inputs. Git preserves executable
bits, not owner/group permissions (the laptop's mode-0700 helpers restore as 0755).

The parent is the already-published `backup/aishell-laptop-2026-12-02` checkpoint.
Only this snapshot commit is new history. The snapshot removes unrelated demos,
sidequests, logs, AI work logs, session lists, and reports from the branch tip;
previously public parent history remains accessible. It does not back up private
data, credentials, provider transcripts, binaries, generated catalogs, dependency
archives, active fix candidates, or the whole dirty checkout.

## Restore and build (Linux)

Install GCC 13, GNU Make, Python 3, BNFC, Bison, Flex, and OpenSSL development
headers/libraries. Build the pinned, checksum-verified Argtable3 dependency with
the included bootstrap script; no prebuilt dependency binary is committed:

```sh
python3 scripts/bootstrap_dependencies.py --only argtable3 --build-root "$PWD/build/module-deps"
make CC=gcc-13 CATALOG_VERSION=0.3.901 test-nl
make CC=gcc-13 CATALOG_VERSION=0.3.901 sanitize-nl
```

The bootstrap downloads only the pinned public Argtable3 source archive. CUnit is
not required by these targets. The dependency commit and SHA-256 are recorded in
`scripts/bootstrap_dependencies.py`. Start with a new dependency prefix; the
bootstrap intentionally refuses existing prefixes. Other test targets may need
CUnit or excluded demo/sidequest resources and were not acceptance gates for this
curated backup.

The optional real-Codex **offline** request-capture test requires Codex CLI
0.172.0 at `/usr/local/bin/codex`; without Codex it reports a skip. These test
commands do not call a real model provider or a board. See
[provider setup and limitations](docs/NL_PROVIDERS.md) and
[host confirmation behavior](docs/NL_INPUT.md). No provider is enabled by default.
Keep credentials outside this repository. Do not copy authentication caches into
this branch or restore them from Git.
