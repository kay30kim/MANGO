# MANGO standalone runtime for QNX

`mango` starts guard/memgov, agent and the local C supervisor in order.
AI is optional and configured in `memgov-supervisor.conf` (default `none`).
The C runtime needs no development PC, studio or PowerShell once it is installed.

## Build and run

From the development PC, with root SSH access already configured:

```powershell
scripts\deploy.ps1 -Standalone -HostAddress <target>
```

This builds and copies nine QNX ELF executables, two default configs and the shared
Studio screen (`web/index.html`) to
`/data/home/root/mango` by default. The build requires the QNX SDK and SSH.
Stop an existing runtime first; deployment refuses an active governor/launcher.
Existing configs, logs and knowledge are kept. New defaults are saved as
`*.conf.dist`; a missing config is initialized from its default.

For offline transfer, run `scripts\build-qnx.ps1 -Standalone` and copy
`.build/standalone-x86_64/mango/` yourself, preserving any existing configs and data.
Add `-Arch aarch64le` to either command for Arm (`.build/standalone-aarch64le/mango/`).
`deploy.ps1 -Standalone -NoBuild` reuses the bundle already built for that architecture.
Without `-Standalone`, deployment installs the separate demo/test payload.

To use a different port or directory, add a named profile to the existing
`qnx.local.json` at the repository root. Preserve the other settings. Example:

```json
{
  "StandaloneTargets": {
    "demo-board": {
      "HostName": "192.0.2.8",
      "Port": 2222,
      "Directory": "/persist/root/mango"
    }
  }
}
```

Use `scripts\deploy.ps1 -Standalone -HostAddress demo-board` after verifying
the device's SSH host key. The profile applies to standalone SSH and SCP only.
It uses the normal OpenSSH configuration and ignores a QEMU-specific
`MEMGOV_SSH_CONFIG`. Use the printed install directory in the commands below.
The development and vehicle test deployments retain their separate paths.

On the QNX console, as root (the deploy script already sets executable permissions):

```sh
cd /data/home/root/mango
chmod +x mango memgov-session memgov memgovctl memgov-identify memgov-guard memgov-agent memgov-supervisor memory_workload
./mango
```

`ready` means memgov responds and the local supervisor holds the control lease.
The start command then returns; the C launcher runs in its own session with logs in
`runtime/mango.log`. Closing SSH or the terminal leaves it running. Manage it
from a QNX console or a new root SSH session:

```sh
./mango status
./mango restart
./mango stop
```

`restart` stops the owned services, restores their limits, and starts them again using
the same config paths, data directory and environment. It returns after the new local
supervisor is ready. Changed config contents are read again; to change paths or the
API-key environment, stop and start explicitly. Restart requires a running launcher.
`stop` waits for cleanup and also succeeds if already stopped. These commands need no
`-c`, `-s` or `-d` options. Failed startup/restart returns a nonzero status.

For foreground debugging, use `./mango --foreground`; **Ctrl+C** stops that run.
Both the QNX supervisor and agent link to shared `libsocket`.
The supervisor opens `runtime/agent.sock` directly. This removes the local bridge process
and two pipes. Keep `io-sock`, pipe (hardware identification), the standard runtime libraries
and `/bin/sh` for command providers. The default configuration needs no external network.
Deploy the agent and supervisor together because rule writes now require the current epoch.
Both deployment modes preserve existing supervisor settings and install defaults as `.conf.dist`.

| Location | Programs and tools |
| --- | --- |
| QNX laptop | C runtime bundle, Studio web files, configs and persistent `runtime/` data. A supported local browser can display Studio. |
| Development PC (optional) | Browser and SSH for the C-hosted Studio; optional memgov-studio (C++17) and the host tests, PowerShell build/deploy launchers. The studio is built by `scripts\build-host.ps1` (also run by `deploy.ps1` without `-Standalone`, and by `demo.ps1`). |

PC tools are not copied by standalone deployment. Its launcher starts local
control; it does not start a viewer or install a local model.

## Policy, data and status

Defaults are next to `mango`:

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
./mango -c my-policy.conf -s my-supervisor.conf -d /persist/mango-runtime
```

From another QNX console, inspect status or run a managed workload:

```sh
./memgovctl status
./memory_workload --mode cache --memgov --live-cache --bytes 262144 --pool-blocks 64 --cache-bytes 16777216 --requests 200
```

Apps start separately. Each service writes `runtime/<program>.log`.

## Collect, record, replay and report in C

After starting `mango`, run these on QNX:

```sh
./memgov-session status
./memgov-session record runtime/sessions --name demo --duration 60
```

The recorder prints the new session directory. Use that path below:

```sh
./memgov-session replay <session-directory> --speed 2
./memgov-session report <session-directory>
./memgov-session report <baseline-directory> <managed-directory> --json
```

Recording is explicit; `mango` does not automatically record to disk.
Without `--duration`, Ctrl+C or SIGTERM finishes the recording and its summary.
This recorder runs in the foreground; closing its terminal ends recording, while
the detached memory manager continues. Reconnection after a governor restart
keeps recording and removes duplicate backlog records.

Each session contains `meta.json`, `stream.ndjson`, `system.csv`, `processes.csv`
and `summary.json`. New sessions never overwrite existing ones. CSV preserves
64-bit byte/time values. Write failures return an error; partial streams remain
available for inspection. The parent of the session base must already exist.

Replay prints telemetry, including recorded decisions, without applying any
commands. `--speed 0` skips delays. This is a data replay, not a QNX GUI.
Reports include memory pressure, sampling gaps, CPU across governor restarts,
decisions, reaction latency, planner forecasts and final cluster counters.
OTA footprint and elastic-service experiment judgements remain PC Studio tools.

The C session server supplies the shared Studio screen with history, recording,
replay and common report metrics. The separate C++ Studio retains its own recorder,
SSH transport, MILP and experiment extensions. `scripts/build-host.ps1` builds both
the portable C command/tests and the C++ Studio (MinGW-w64 and CMake required).
On the development PC, `record ... --stdin` accepts piped NDJSON; replay and
report read copied QNX recordings without a QNX OS.

The viewer keeps at most 16 MiB of raw records and 8 MiB of recent samples
(also capped at 200,000 records and 360 samples). Recording streams to disk;
replay reads one line at a time. Reports stop with an error above one million
samples/values per metric, or a 256 KiB record/report, rather than truncate data.

## Studio on QNX and an external PC

The same C `memgov-session` executable serves the existing Studio HTML/JavaScript
and its data API. No Rust or Python process is needed to view it.
After starting the manager, run it from the installed directory on QNX:

```sh
./mango serve
```

It listens on `127.0.0.1:8765`. On the **QNX laptop**, open
`http://127.0.0.1:8765/` in its browser. On an **external PC** with SSH access, forward
that port and keep this SSH connection open:

```sh
ssh -N -L 8765:127.0.0.1:8765 root@QNX_IP
```

Open `http://127.0.0.1:8765/` in the PC browser too. Both screens read the same
QNX server; each has its own chart window and report selection. Recording is shared:
start/stop in one screen is visible in the other. The page shows memory graphs,
processes, policy decisions, recent solver/AI activity, saved sessions and reports.
PC-only experiment and policy controls are hidden; the local supervisor keeps control.

The QNX image must already provide working graphics and a modern JavaScript/canvas
browser. These files do not install either. Local browsing has not yet been verified
on the physical QNX laptop; external viewing works without target graphics.

`serve` stays in the foreground: Ctrl+C/SIGTERM stops the server and finishes
its recording. Closing its terminal stops this server; the detached manager keeps
running. Start it from a persistent QNX console when the viewing SSH link may close.

| Method and path | Result |
| --- | --- |
| `GET /api/status` | Connection state, latest sample, sample age, recording path and capabilities. |
| `GET /api/records?after=0` | Raw events, a `next` cursor and status. At most 64 records per page; `reset` marks an expired/future cursor. |
| `GET /api/sessions` | Up to 256 saved session directory names; `truncated` indicates the limit. |
| `GET /api/report?id=SESSION_ID` | The common C report for a listed session. Without `id`, reports the active recording or the loaded replay. |
| `GET /api/supervisor` | Complete JSON events from the last 64 KiB of `runtime/memgov-supervisor.log`, including solver and AI activity. |
| `POST /api/recording` | Body `start` or `stop`; start requires a live connection. |

The default is read-only. To enable recording commands, set `MEMGOV_WEB_TOKEN`
before starting the server: 32–128 random ASCII letters/digits, `-` or `_`.
Enter the same token in Studio's **Access token** field to enable recording.
It stays in page memory, not a cookie, browser storage or URL. API clients send
`Authorization: Bearer TOKEN` with each POST. Cross-origin browser requests
are rejected. No token is printed or accepted in a URL. Memory-policy commands,
AI calls and runtime start/stop are not HTTP routes; the existing C supervisor
and `mango` remain responsible for them.

Use `--sessions DIRECTORY` and `--runtime DIRECTORY` for nondefault paths.
The default screen directory is `web` relative to the current directory;
`--web DIRECTORY` selects another copy of the same Studio files.
The default session base is `runtime/sessions`; its parent must already exist.
`--listen IPv4:port` changes the address (port `0` picks and prints a free port).
For a trusted network without an SSH tunnel, set the token and use
`--listen 0.0.0.0:8765`; browse to `http://QNX_IP:8765/` from the external PC.
Listening outside loopback requires the token on **every API** request. Only the
two public screen files load before login. This small server uses HTTP; use the
SSH tunnel for encrypted remote access, including the token.

On the development PC, copied records can exercise the same server:

```powershell
.build\host\memgov-session.exe serve --replay PATH_TO_SESSION --web host/memgov-studio/web
```

Replay serving loads a bounded history and never controls QNX or records again.
The same graphs and report button work for a copied session; current supervisor
logs are excluded from replay. Reloading a screen never restarts the manager.
HTTP requests, responses and clients are bounded; one slow client does not block
other clients. Reporting a stream over 16 MiB returns HTTP 413; use the existing
`report` command for those files. Write errors stop recording and appear in `last_error`
while viewing continues. The QNX build now links `memgov-session` to `libsocket`,
which is already used by the agent and must be present on the target.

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
The C++ Studio and its MILP experiments remain separate PC tools;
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
- `stop` or SIGTERM stops services in reverse order and restores owned limits.
  Logs and knowledge remain. Detached mode ignores terminal hangup; `--foreground`
  retains Ctrl+C and terminal-hangup shutdown.
- The governor claims `memgov-owner` before journal recovery. If old records are unreadable
  or recovery fails, the governor switches to observation only and standalone readiness fails.
  Inspect the journal and logs before restarting. A journal write failure stops enforcement
  and triggers an attempt to restore owned limits.
- The guard restarts memgov after failure; recovery exceeding ten seconds or
  guard exit shuts the stack down and recovers the journal.
- Agent/supervisor exit reports **degraded**; basic memgov policy continues.
  Stop and restart to restore the full stack.
- Exit status: `0` success, `1` failure/degraded/not running for status or restart,
  `2` invalid arguments. After detached startup, use `status` and the logs for health.

SIGKILL cannot run cleanup; stop surviving services before restarting.
No boot settings are installed or changed. After reboot, start `./mango` manually.

## Verification

`powershell -NoProfile -File tests\test_deploy.ps1` checks bundle selection and
deployment failure handling with fake SSH/SCP; it never connects to a target.

```powershell
scripts\test-memgov.ps1 -HostAddress <target>
```

After the integration checks, this runs `memgov-run-test`, `memgov-advisor-test` and `memgov_session_test` on the
target as root (no memgov may be running): the runtime's lifecycle, duplicate and foreign owners,
the crash of each helper, exact limit restoration, each advisor provider, the C solver and fenced
`SET_CAP` on real QNX limits; then the advisor contract, provider timeouts and cleanup, and mocked
Responses and Chat Completions exchanges. A link named `curl` to the test program stands in for curl:
no network or real API calls, so it does not measure AI quality or savings. The solver's golden
cases (`tests/memgov_solver_test.c`, scores from the studio's optimizer) run on the host with
`scripts\build-host.ps1` or `make test`.

The C lifecycle tests also cover detached startup, terminal hangup, status/stop/restart,
failed restart cleanup and retained knowledge. The C session tests cover exact CSV/NDJSON,
bounded history, reports, live QNX collection/reconnection/replay, HTTP authentication,
two clients, recording, supervisor logs and screen delivery. These run on the selected
idle QNX target; a QEMU pass does not replace physical-laptop verification.

The [QNX review](qnx-review.md) includes baseline comparisons, a stopped-agent test
and instructions for measuring the idle runtime and simulated cluster.
