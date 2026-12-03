# socket-ping

Load `socket-ping` from the AiShell catalog with `:load socket-ping`. Run
`socket-ping SOCKET` with the absolute path to a trusted local Unix stream
service. Use `socket-ping -h` for help.

The client sends `PING` followed by LF. The first reply line must contain
`OK `, 1 to 256 printable ASCII bytes, and LF. The command prints only the
reply text and LF. It closes the connection after the first line; later bytes
are not part of the reply. It does not interpret reply text as a command.

One monotonic, one-second deadline covers the connect, send, and receive
operations. The client does not reconnect or replay a request. Interrupted
or temporarily unavailable send/receive operations can resume within the
same deadline. The deadline does not cover stdout. On invocation errors the
command returns 2. On exchange errors it reports the error on stderr,
returns 1, and prints no reply. Success returns 0.

Run the local service fixture and focused regressions with:

```sh
make CC=gcc-13 CATALOG_VERSION=0.4.44 test-socket-ping
```

Use an unused catalog version if this version already exists.
