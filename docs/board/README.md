# Luckfox Pico

The Pico runs the C host, command packages, and MCP relay. Model clients and
authentication stay on the laptop.

Previously used client launcher:
`/home/name/.local/bin/aishell-pico-mcp`.
Its SSH configuration was `/home/name/.config/aishell/pico-ssh.conf`.
These paths are historical connection evidence, not proof of current access.

The last recorded service permitted one MCP client. Release the owning client
before connecting another. The restricted SSH key starts only the fixed relay;
it does not provide a general shell. Keep strict host-key checking enabled.

Known USB serial: `2536f0fce3deb8b6`.
The target uses ARM hard-float and `/lib/ld-uClibc.so.0`. Check the actual board
and matching vendor SDK before building or testing unload behavior.

`scripts/build_arm.py` builds off-board artifacts with explicit dependency
paths. It does not deploy them. Deployment, service changes, and package
lifetime changes require separate approval and target verification.
