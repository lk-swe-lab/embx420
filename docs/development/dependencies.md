# Dependency boundary and notices

The local build has a PIC Argtable3 header, static archive and full license
under `build/module-deps/argtable3`. These files are not published in Git.
The historical input hashes are in `docs/history/SOURCE.json`.

The original bootstrap records Argtable3 3.2.2 at commit
`f25c624e3a5a65f4d1897aa7d51c897f8f8098d0`, archive URL:
https://codeload.github.com/argtable/argtable3/tar.gz/f25c624e3a5a65f4d1897aa7d51c897f8f8098d0

Repository-recorded archive SHA-256:
`a0fc43317d31447dc2dda5852e71e4089e7eb4ed8429e2315a36533cfb4ce9e3`.
This is not an upstream signature or proof of a reproducible prebuilt archive.
The existing installed archive was copied and hash-checked, not downloaded or
rebuilt. Its provenance claim is limited to that authenticated local input.

For a fresh clone, install Linux build tools, GCC 13, Make, Python, BNFC,
Bison, Flex, binutils, and OpenSSL development headers. Then, from the
repository root, build the pinned dependency when network use is authorized:

```sh
python3 scripts/bootstrap_dependencies.py --build-root build/module-deps --only argtable3
make
```

The bootstrap refuses an existing prefix. Do not run it over the current
local dependency. It invokes `cc` directly; use a matching compiler/assembler
pair. The Makefile prefers GCC 13 when installed, but that choice does not
change the bootstrap's compiler. The unused CUnit branch is retained for
source provenance; CUnit is not required by this focused project.

The full included Argtable LICENSE retains BSD-3-Clause and bundled getopt,
Tcl and other notices. Original source copyright notices are preserved.
No top-level project license was present in the supplied source. This cleanup
does not invent a license or grant rights to third-party material.

System prerequisites are not copied: Linux/procfs, compatible ELF/libc,
OpenSSL headers and libcrypto, compiler, linker, Make, Python, BNFC/Bison/Flex.
The native build uses libcrypto.so.3 and libc.so.6; this machine's libcrypto
also needs libz and libzstd. No source-tree RPATH/RUNPATH is required.
