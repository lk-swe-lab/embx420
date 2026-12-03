# Local `@` proposals (laptop)

Set `BNF_NL_HELPER` to an absolute path to a trusted local executable. In the
AiShell loop, enter `@` as the first byte of a line, followed by your request.
Read the exact JSON proposal on stderr. Enter `yes` on a separate line to call
the tool once. Any other line or EOF declines. The result prints as JSON on
stdout; proposal, decline and execution status are separate stderr events.

The helper receives your request as one argument and a JSON `{"tools":[...]}`
snapshot on stdin. The snapshot uses the ordinary MCP `tools/list` descriptors
and live route state. It has no package-admin tools and requires no MCP client
or socket. `list_files` still requires a configured workspace. Host credentials,
extra descriptors, and the interactive input stream are not passed to the helper.

The helper must exit zero and return one printable ASCII JSON line (at most
4096 bytes, plus an optional LF). The default deadline is one second.
`BNF_NL_TIMEOUT_MS` can select 1..120000 decimal milliseconds. Invalid values
stop input before helper startup. The setting is not forwarded to the helper.
Example:

```json
{"name":"hello","arguments":{"name":"learner"}}
```

AiShell validates the proposal with the ordinary MCP tool rules before it asks
for confirmation. It never interprets the proposal as shell text. There is no
second helper call. Invalid proposals or helper failures stop input; AiShell
does not invent a fallback. The deterministic offline helper in the test suite
stands in for a provider and never contacts one. No provider is enabled by
default. See [laptop model helpers](NL_PROVIDERS.md) for the optional Codex
subscription and separate OpenAI API adapters.

This Linux/glibc 2.34+ laptop feature is opt-in; builds can omit it with
`CPPFLAGS=-DAISHELL_NO_NL`. MCP waits while the operator confirms, so tool routes
cannot change during review. The helper runs with user permissions before
confirmation and is not sandboxed. Feed `yes` only from trusted input.

Run `make test-nl`, `make sanitize-nl`, and `make test-mcp-transport` to check the
local flow and catalog parity.
