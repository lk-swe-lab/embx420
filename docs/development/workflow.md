# Repository workflow

Use `aishell-gold` as the only active AiShell repository.
The remote is `git@github.com:lk-swe-lab/embx420.git`.

Use one branch per experiment:

```sh
git switch -c experiment/short-name
```

Commit or otherwise preserve current changes before switching branches.
Review the diff and run the relevant tests before merging. Never use a force
push for cleanup. Historical branch tips remain available locally.

Old working directories, including staged and untracked work, were preserved
in private archives outside this repository before removal. Do not publish
those archives, private course material, or the agent's session database.
