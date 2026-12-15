# export

Load `pkg load export`, then use one assignment:

```text
export KEY=VALUE
export --json KEY=VALUE
export -h
```

Use `[A-Za-z_][A-Za-z0-9_]*` for KEY. VALUE can be empty and can contain
more equals signs. Quote spaces with the existing shell word syntax.
Options can precede or follow the assignment. `--` ends option parsing.
Help needs no assignment. All supplied arguments must be valid even with help.

Plain success is silent. JSON is `{"key":"KEY","value":"VALUE",`
`"committed":true}` followed by a newline. Invalid UTF-8 in JSON mode is a
syntax error before mutation. Plain values keep their bytes.

Status: 0 success, 1 provider or output failure, 2 syntax error.
A reporting failure after commit does not undo the value. A failed or refused
provider call preserves the old value. This is one assignment, not a batch.
No listing, bare names, export attributes, expansion or POSIX shell grammar
is supplied. This command is a package, not a parser assignment or builtin.

The host changes its libc environment on its initial main thread, only in
one non-nested legacy command call with no active worker invocation.
Preparation, workers, non-owner threads and provider reentry are refused.
Host-owned readers stay sequential. env borrows strings only during its call;
the provider copies its inputs and uses checked allocation before setenv.
The existing required ABI prefix is unchanged. Earlier, NULL, truncated or
unsupported service tables refuse mutation; help remains available.

Later explicit external children inherit committed values. A running child
keeps its own environment. The helper still receives only PATH and LC_ALL.
All valid names are allowed, including HOME, TMPDIR, PATH and BNF_NL_HELPER.
These names can change later storage, executable or shell behavior. PATH does
not enable implicit command search. No provider or network call is needed.

Native modules are trusted and must obey the lifecycle. This service does not
make arbitrary raw getenv/setenv calls or retained native threads safe.
Pipeline, background and redirected export forms are rejected before effects.

Run `make test-export` for synthetic shell and normal/ASan/UBSan provider
checks. Run `make sanitize-export` for a separately instrumented export DSO
and host in a private catalog copy. Never use real inherited environments in
listing tests. The external Fix28 review receipt records test logs and hashes.
