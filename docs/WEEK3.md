# Week 3 manual shell

Build with `make week3`. The binary is `build/week3/mysh`.
Use the same Argtable3 dependency as the other command targets.

- `build/week3/mysh pwd -P` selects `pwd` explicitly.
- A link named `pwd` or `cd` selects that command by basename. The callback
  receives the original argument vector, including the invoked path.
- With no command, `mysh` reads one command per line until EOF. `cd child`
  followed by `pwd` uses the new directory in the same process.

The shell manually splits words on ASCII whitespace. A line can contain up
to 4096 bytes (not counting the newline) and 64 words. It rejects quotes,
backslashes, NUL, and pipeline, redirection, and job operators in input lines.
It does not expand words. Explicit and basename invocation pass arguments
unchanged. At EOF the shell returns the last nonblank line's status (0 if
none). An invalid line returns 2; an unknown command returns 127. Neither
runs a command prefix or searches PATH.

This target links `cd`, `pwd`, and `echo` directly. Argtable3 handles the
`cd` and `pwd` options, not shell input. This target does not use the
generated parser, dynamic command loading, or child processes.

`mysh echo one two` writes `one two` and a newline. A link named `echo`
selects the same command. Only `-h` alone shows help. There is no option
to omit the newline or interpret escapes. The final host uses the same
command code after `:load echo`.

Run `make test-week3` for the focused regression.
