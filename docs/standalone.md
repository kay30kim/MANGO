# Standalone QNX runtime

`memgov-run` starts guard/memgov, agent and the local C supervisor in order.
AI is optional and configured in `memgov-supervisor.conf` (default `none`).
The C runtime needs no development PC, studio or PowerShell once it is installed.

## Build and run

From the development PC, with root SSH access already configured:

```powershell
scripts\deploy.ps1 -Standalone -HostAddress <target>
```

This builds and copies eight QNX ELF executables and two default configs to
`/data/home/root/memgov`. It needs the QNX SDK and SSH, not the host tools (MinGW-w64, CMake).
Stop an existing runtime first; deployment refuses an active governor/launcher.
Existing configs, logs and knowledge are kept. New defaults are saved as
`*.conf.dist`; a missing config is initialized from its default.

For offline transfer, run `scripts\build-qnx.ps1 -Standalone` and copy
`.build/standalone-x86_64/` yourself, preserving any existing configs and data.
Add `-Arch aarch64le` to either command for Arm (`.build/standalone-aarch64le/`).
`deploy.ps1 -Standalone -NoBuild` reuses the bundle already built for that architecture.
Without `-Standalone`, deployment installs the separate demo/test payload.

On the QNX console, as root:

```sh
cd /data/home/root/memgov
chmod +x memgov-run memgov memgovctl memgov-identify memgov-guard memgov-agent memgov-supervisor memory_workload
./memgov-run
```

`ready` means memgov responds and the local supervisor holds the control lease.
Press **Ctrl+C** to stop. Both the QNX supervisor and agent link to shared `libsocket`.
The supervisor opens `runtime/agent.sock` directly. This removes the local bridge process
and two pipes. Keep `io-sock`, pipe (hardware identification), the standard runtime libraries
and `/bin/sh` for command providers. The default configuration needs no external network.
Deploy the agent and supervisor together because rule writes now require the current epoch.
Both deployment modes preserve existing supervisor settings and install defaults as `.conf.dist`.

| Location | Programs and tools |
| --- | --- |
| QNX laptop | C runtime bundle, configs and persistent `runtime/` data. |
| Development PC (optional) | memgov-studio (C++17) and the host tests, PowerShell build/deploy launchers. The studio is built by `scripts\build-host.ps1` (also run by `deploy.ps1` without `-Standalone`, and by `demo.ps1`). |

PC tools are not copied by standalone deployment. Its launcher starts local
control; it does not start a viewer or install a local model.

## Policy, data and status

Defaults are next to `memgov-run`:

- `memgov-standalone.conf`: managed app names and budgets; `memory_workload`
  starts with 12 MiB. Add your real apps; unlisted apps are not managed.
- `memgov-supervisor.conf`: planner, learning and AI settings; the launcher selects
  local communication and data paths, preserving your AI settings.
- `runtime/`: service logs, limit journal, socket and persistent knowledge.

Use a persistent filesystem for data; QNX `/dev/shmem` lacks the required
directory/file operations. The parent must exist, directories must be owned by
root without group/other write access, and the socket path must fit QNX's limit.

Optional paths (relative to your current directory):

```sh
./memgov-run -c my-policy.conf -s my-supervisor.conf -d /persist/memgov-runtime
```

From another QNX console, inspect status or run a managed workload:

```sh
./memgovctl status
./memory_workload --mode cache --memgov --live-cache --bytes 262144 --pool-blocks 64 --cache-bytes 16777216 --requests 200
```

Apps start separately. Each service writes `runtime/<program>.log`.

## Local C solver

`solver=1` (default) runs the port of Studio's trend/peak model, 30-second
simulation and tier/freeze grid search inside the supervisor. `solver.reserve_mib`
sets the reserve floor (128 MiB by default); the critical exit threshold plus
16 MiB is also respected. Use `solver=0` to keep only the existing reclaim/rule path.

It keeps bounded history for at most 256 processes, waits for six samples spanning
five seconds, and discards incomplete, stale or dry-run telemetry. Searches run
at most once per five seconds with a 50 ms deadline. A timeout discards the result
and keeps the existing policy. Changes require at least 5% and 10 predicted cost
units of improvement. The solver runs only after a new valid sample arrives. A command
starts a 15-second holdoff. An explicit rejection with `applied=false` allows another
search on the ordinary five-second cycle. Uncertain delivery keeps the holdoff.
Caps precede tier relaxations. The governor checks
the lease token, sample age, process identity and current policy before enforcing.

This ports the studio's fast grid planner, not the HiGHS MILP: it considers tier pairs and
freezing up to three growing background processes. It does not search all normal
process budgets or remove old remote caps. Lease loss/release restores those caps.
The studio, its MILP experiments, screen, recorder and tests remain PC tools;
they are not needed by this standalone runtime. Predicted scores are not measured
memory savings. Inspect `solver`, `solver_command` and `command_ack` in the supervisor log.

## Optional AI advisor

Set `ai.provider` in `memgov-supervisor.conf` (or your `-s` configuration):

| `ai.provider` | Required setup |
| --- | --- |
| `none` | Local C solver, forecasting and rule-based control; no AI calls (default). |
| `api` (or `openai`) | Any OpenAI-compatible endpoint: `ai.api=responses` (OpenAI's Responses API, default) or `chat` (Chat Completions: OpenAI, Gemini, Mistral, Groq, OpenRouter, or a local Ollama, vLLM, LM Studio, llama.cpp), at `ai.base_url` (default `https://api.openai.com/v1`; plain http only to this machine). Needs QNX `curl` on `PATH`, its shared libraries, trusted CA certificates and network access for a remote endpoint, and the key in the variable named by `ai.key_env` (default `OPENAI_API_KEY`; empty for a keyless local server). `ai.model` defaults to `gpt-6.1-terra` on OpenAI's endpoint and is required for any other. |
| `command` | Set `ai.command` to a local executable that reads one request from stdin, returns one JSON answer and exits; an on-device model is not bundled. |
| `replay` | Set `ai.replay` to recorded test answers; records are labelled replay, not live AI. |

Install curl and its TLS dependencies through your QNX image setup; the bundle
contains the C programs. Keep the key in the environment, not a config or command
argument. Curl receives it over stdin and verifies TLS.

Only an unresolved or failed incident (e.g. timeout, denied grant, termination, contiguous allocation failure or a severe unexplained failure) triggers consultation within cooldown/hourly limits. Novelty alone is insufficient. AI runs separately; errors and timeouts leave local control running. The persisted diagnosis history is reloaded across restarts and matching hypotheses are included as untrusted context.

The incident includes a bounded typed failure log. Up to three engineering improvements per answer are persisted as advisory text only; they cannot execute commands or set policies.

Answers are validated before use. Proposed rules pass grammar, target-safety
and incident replay checks, then shadow observation before promotion. AI-origin rules require at least four shadow hits with zero false alarms (or a higher configured hit floor); deterministic mining retains its configured threshold. Matching prior hypotheses carry observed outcomes for the same rule identity, version and body. These observations are not a causal proof of prevention. The C
rule advisor is strategic only; Studio's tactical tier/cap advisor is retired. See [Strategic AI only](ai-strategic-only.md).

Events: `runtime/memgov-supervisor.log`; answers/errors:
`runtime/supervisor-kb/sup-ai.kb`.

## Shutdown and failures

- Duplicate launchers and an existing controller/socket are refused.
- The governor claims `memgov-owner` before journal recovery. If old records are unreadable
  or recovery fails, the governor switches to observation only and standalone readiness fails.
  Inspect the journal and logs before restarting. A journal write failure stops enforcement
  and triggers an attempt to restore owned limits.
- Ctrl+C, SIGTERM or terminal hangup stops services in reverse order and
  restores owned limits. Logs and knowledge remain.
- The guard restarts memgov after failure; recovery exceeding ten seconds or
  guard exit shuts the stack down and recovers the journal.
- Agent/supervisor exit reports **degraded**; basic memgov policy continues.
  Stop and restart to restore the full stack.
- Exit status: `0` normal stop, `1` failure/degraded, `2` invalid arguments.

SIGKILL cannot run cleanup; stop surviving services before restarting.
This launcher runs in the foreground; boot-time installation is separate.

## Verification

`powershell -NoProfile -File tests\test_deploy.ps1` checks bundle selection and
deployment failure handling with fake SSH/SCP; it never connects to a target.

```powershell
scripts\test-memgov.ps1 -HostAddress <target>
```

After the integration checks, this runs `memgov-run-test` and `memgov-advisor-test` on the
target as root (no memgov may be running): the runtime's lifecycle, duplicate and foreign owners,
the crash of each helper, exact limit restoration, each advisor provider, the C solver and fenced
`SET_CAP` on real QNX limits; then the advisor contract, provider timeouts and cleanup, and mocked
Responses and Chat Completions exchanges. A link named `curl` to the test program stands in for curl:
no network or real API calls, so it does not measure AI quality or savings. The solver's golden
cases (`tests/memgov_solver_test.c`, scores from the studio's optimizer) run on the host with
`scripts\build-host.ps1` or `make test`.

The [QNX review](qnx-review.md) includes baseline comparisons, a stopped-agent test
and instructions for measuring the idle runtime and simulated cluster.
