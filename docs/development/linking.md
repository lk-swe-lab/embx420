# Dynamic loading and unloading

Start with David Wheeler's free introduction:
https://dwheeler.com/program-library/Program-Library-HOWTO/x172.html

Book: Michael Kerrisk, *The Linux Programming Interface*, Chapter 42,
“Shared Libraries”: https://man7.org/tlpi/

API reference: https://man7.org/linux/man-pages/man3/dlopen.3.html

`dlclose()` releases a loader reference. It does not clear function pointers
held by the application. `unlink()` removes a file name, not mapped code.
Safe unloading needs a package shutdown contract and release of every borrowed
callback and descriptor. The current ABI retains published handles until exit.

Upstream uClibc-ng loader source:
https://github.com/wbx-github/uclibc-ng/blob/master/ldso/libdl/libdl.c

Upstream master is not proof of the Pico's exact loader behavior. Identify the
board version and inspect its matching source before changing the lifetime ABI.
