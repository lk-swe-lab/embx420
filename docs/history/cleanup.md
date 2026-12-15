# Cleanup checkpoint

Date: 2026-12-14.

Use `aishell-gold` as the one active AiShell repository. Experiments use
branches. The cleanup branch is `cleanup/structured-gold`; it does not replace
remote `main` without a later merge.

## Structure

The root contains the entry guide, project rules, Makefile, source, grammar,
package inputs, scripts, tests, and documentation. Generated files stay in
ignored `build/`. Guides are grouped by development, command, interface, and
board. Earlier reports and the original source manifest are marked historical.

Five old working directories were removed only after complete private archive
comparison. All 28 local historical branch tips were copied into this repository.
Staged and untracked work is preserved in the archives, not silently merged.
The unrelated DE2-115 FPGA project is separately archived, not published here.
Earlier workspace handoffs, plans, board notes, and scripts are sorted privately.

Private recovery path:
`/home/name/Documents/.aishell-archive/20261214-cleanup`.
Its JSON receipts record archive hashes and exact document moves. Archives are
outside Git. Course material, notes, and unrelated projects are not cleanup
or publication targets. No agent conversation history was imported.

## Verification

- All 175 application, grammar, build-script, test, and package input files
  match the pre-cleanup gold archive in bytes and permission bits.
- `make all` passed.
- `make test` passed in both a fresh temporary build export and the retained
  working directory: 216 Python unittest executions per run, plus C fixtures.
- The first local test attempt stopped at an old immutable compatibility
  fixture whose bytes differed. That fixture was preserved privately, then
  regenerated from current local inputs. No application source fix was made.
- Current document links were checked locally. Historical links describe their
  original locations and are not treated as current operating instructions.
- The full diff against remote main reports trailing whitespace in unchanged
  gold C inputs. Source bytes remain preserved; cleanup does not claim that
  inherited source is style-clean.

No board connection, deployment, service restart, or runtime unload test was
performed during cleanup. Package unloading remains separate work.
