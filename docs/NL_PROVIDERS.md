# Laptop model helpers

These helpers propose one MCP call. AiShell validates it, shows the JSON, and
requires `yes` before dispatch. They do not run shell text or expose model tools.
They are optional laptop files, not board components or a general agent loop.

## ChatGPT subscription (preferred)

Use Codex CLI **0.172.0** at `/usr/local/bin/codex`, already logged in through
`codex login`. Check with `codex login status`. The adapter uses Codex's normal
login handling. Do not copy its tokens or put them in AiShell configuration.
No OpenAI API key is used by this backend.

From the source tree:

```sh
export BNF_NL_HELPER="$PWD/scripts/codex_helper.py"
export BNF_NL_TIMEOUT_MS=120000
./build/aishell --catalog /absolute/catalog.json --load hello
```

Enter `@ greet the learner`, inspect the proposal, then enter `yes` or `no`.
Only tools in the current MCP catalog can be proposed. For `list_files`, load
`ls` and start MCP with a selected benign workspace as described in HOST.md.
The shell's current directory alone does not select an MCP workspace.

The reviewed model is `gpt-6.1-sol` with low reasoning. Its private model
metadata disables shell and patch tools. Explicit settings disable browser,
computer, image, web, MCP apps, plugins, hooks, agents, goals and other tools.
User config and rules are ignored. Skills and environment context are not sent.
The CLI starts in a new empty owner-only directory under `~/.cache/aishell`.
It sees only the query and exposed catalog as variable model input, plus fixed
Codex protocol instructions. The helper checks the exact CLI version and rejects
other versions. Do not update the version pin without rerunning the no-tools
request-capture test and reviewing the matching official source:
[tool registry](https://github.com/openai/codex/blob/rust-v0.172.0/codex-rs/core/src/tools/spec_plan.rs)
and [configuration schema](https://github.com/openai/codex/blob/rust-v0.172.0/codex-rs/core/config.schema.json).

The actual CLI's offline HTTP test verifies `tools: []` in the request. It also
seeds private config, AGENTS.md and skills and checks they are absent from model
input, including an explicit skill-name mention. This is a tool-exposure check,
not an OS sandbox for Codex itself. Codex is trusted local software with normal
access to its own auth/cache. This candidate was checked with no system Codex
config or requirements files. The helper refuses either `/etc/codex/config.toml`
or `/etc/codex/requirements.toml` if present. Review managed configuration before
changing that refusal on another machine.

One helper invocation has a 90-second CLI deadline and a 64-KiB event-output
limit. The CLI must end successfully with one final JSON message and one
completed turn. Error, tool-call, excess, incomplete or malformed output fails
closed. Codex may perform its own bounded transport reconnects; the adapter does
not repeat a completed invocation. No session transcript is retained by the
adapter; Codex runs with `--ephemeral` but may update its normal local cache.

## OpenAI API (separate, currently quota-blocked)

`scripts/openai_helper.py` uses only Python's standard library and verified HTTPS
to `api.openai.com/v1/chat/completions`. It does not use proxies, redirects,
provider URL overrides or SDK retries. It defaults to `gpt-4.1-mini`, with
256 completion tokens and `store: false`. The process deadline is 20 seconds;
response JSON is limited to 64 KiB and the proposal to 4096 ASCII bytes.

The application alone reads `~/.config/aishell/openai.key`, using the home from
the OS account record, not inherited HOME. Require mode 0600 for the key and
0700 for its directory. Never put a key in arguments, logs, prompts, Git, or the
board. An optional mode-0600 `openai.json` in that same directory accepts only:

```json
{"model":"gpt-4.1-mini"}
```

Select this backend only after API quota is restored:

```sh
export BNF_NL_HELPER="$PWD/scripts/openai_helper.py"
export BNF_NL_TIMEOUT_MS=30000
```

The parent's API preflight authenticated `/v1/models`, but generation returned
HTTP 429 `credit_balance_exhausted` / `insufficient_quota`. No additional live
API request was made for this candidate. A ChatGPT subscription does not restore
API credits. API generation remains unverified; do not claim it works live.

## Offline checks

```sh
make CC=gcc-13 test-nl
make CC=gcc-13 sanitize-nl
```

Neither target makes a subscription/API request. The real-CLI offline test
uses an empty test HOME and a loopback fake provider; no saved auth is loaded.
It is skipped if Codex is not installed. All other tests use deterministic
fixtures. Unsupported catalog schema constraints fail closed. The C host remains
the authority for workspace paths, live exposure and exact confirmation.
