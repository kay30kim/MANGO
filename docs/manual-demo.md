# Manual QNX session with the live Studio view

Start and stop applications yourself from a QNX shell and watch the `memgov studio` graphs in the
browser. `report.html` is not the live view. Everything below uses this repository only: a QNX 8.0
target (the QEMU guest from `scripts\qemu-target.ps1`, or the laptop booted from the USB image), the
programs installed by `scripts\deploy.ps1`, and `memgov-studio`.

| Window | Role | What you control |
| --- | --- | --- |
| PowerShell 1 → SSH as `qnxuser` | QNX shell | start and stop applications, create load |
| PowerShell 2 | Studio server on Windows | start and stop it, see where it records |
| Browser | live Studio | graphs, Planning, Ask AI once, scenario selection |
| Optional: PowerShell 3 → SSH as `root` | a second QNX shell | `memgovctl top`, application logs |

## 1. Target and programs

For a QEMU guest (`start` prints its name and the `$env:MEMGOV_SSH_CONFIG` line to set):

```powershell
scripts\qemu-target.ps1 start -Name lab
$env:MEMGOV_SSH_CONFIG = '<dir>\ssh_config'      # as printed
scripts\deploy.ps1 -HostAddress memgov-lab
```

For the laptop: `scripts\deploy.ps1 -HostAddress qnx-amd.local`. `deploy.ps1` builds the QNX programs,
the host programs and Studio, and installs them; the manual lab goes to `~/memgov-lab` of `qnxuser`:
`safety-ui`, `nav-cache` and `media-cache` (hard links to the C++ cache service `memory_workload`, so
each runs under its own program name), `pressure-load` (`memload`) and
[`manual-lab.sh`](../scripts/target/manual-lab.sh).

Start memgov with the three-application policy ([`memgov-multi.conf`](../config/memgov-multi.conf):
`safety-ui` critical, `nav-cache` normal, `media-cache` background):

```powershell
ssh root@<target> "cd /data/home/root/memgov; (nohup ./memgov-guard -- ./memgov -c memgov-multi.conf > /tmp/memgov-guard.log 2>&1 < /dev/null &)"
```

For a QEMU guest, every `ssh` here is `ssh -F $env:MEMGOV_SSH_CONFIG root@memgov-lab` (or `qnxuser@memgov-lab`).
Only `memgov-guard` and `memgov` are running; no application has started yet.

## 2. Open Studio

In the second PowerShell window, observation only (host Planning off):

```powershell
.build\studio\memgov-studio.exe live --host <target> --no-optimizer --record manual --open
```

With the OpenAI advisor behind **Ask AI once** (only when the host has `OPENAI_API_KEY`; the key is
never sent to the target or printed):

```powershell
$studio = (Resolve-Path .build\studio\memgov-studio.exe).Path
$ai = ConvertTo-Json -Compress @($studio, 'advisor-openai', '--out', 'sessions\manual-api')
.build\studio\memgov-studio.exe live --host <target> --no-optimizer --record manual --advisor-command $ai --advisor-deadline-ms 30000 --open
```

The browser opens at `http://127.0.0.1:8765/`; if the port is taken, use the address Studio prints.
For the QEMU guest, use `--host memgov-<name>` in a window where `$env:MEMGOV_SSH_CONFIG` is set as
`qemu-target.ps1 start` printed: Studio, like the scripts, takes the port, key and pinned host key from it. Starting Studio or turning Planning on never makes a paid request.

`--no-optimizer` starts with host Planning off. **memgov's QNX rules still apply**, so this state is
not an unmanaged baseline.

## 3. Start applications and watch the graphs

In the first window, `ssh qnxuser@<target>`, then:

```sh
~/memgov-lab/manual-lab.sh apps
```

The three applications serve requests for about ten minutes (30,000 requests at 20 ms); their logs are
`/tmp/manual-safety-ui.log`, `/tmp/manual-nav-cache.log` and `/tmp/manual-media-cache.log`. Check that
`safety-ui`, `nav-cache` and `media-cache` appear under `Managed processes` as critical, normal and
background. The graphs show QNX private memory per process, which is not exactly the cache payload and
not the QEMU working set on Windows.

After about 30 seconds of requests, in the same QNX shell:

```sh
~/memgov-lab/manual-lab.sh pressure
```

Watch `Free RAM`, the pressure level, and each application's memory and cap while the load rises and
falls. Click `Planning off` to switch to `Planning on`: the Windows solver takes control. Turning it
off again releases the host lease and returns control to memgov's QNX rules.

To try the real AI, click `Ask AI once` while the applications run with Planning on. The solver keeps
planning during the request. `rejected / no_meaningful_improvement` means the proposal was not better
than the solver's plan and was not applied. `confirmed` means QNX confirmed the policy was applied; it
**does not prove a measured memory saving**. `Mock (demo)` is a local demonstration algorithm, not an
external AI.

Cache hit, miss and reclaim results are in the application logs:

```sh
cat /tmp/manual-nav-cache.log
cat /tmp/manual-media-cache.log
```

These applications are synthetic cache loads, not services that download maps from a real server.
The cockpit and OTA scenarios below are also memory-load and file-verification demonstrations.

## 4. Showing a comparison on video

Changing Planning in the middle of one run changes the time window and the cache state. For a
comparison, run the **same scenario twice from the start** from `Scenario battery` at the bottom of
Studio. Stop the manual applications first:

```sh
~/memgov-lab/manual-lab.sh stop
```

1. Select `Digital cockpit: leak + OTA burst`.
2. Choose the `baseline (dry-run)` mode and click `Run on the VM`.
3. Record 60 seconds of cache growth, OTA load, Free RAM and cluster frames.
4. When it finishes, select `managed` for the same scenario and run it again.
5. Compare peak memory, minimum Free RAM, frames lost to memory and completion over the same window.

This mode restarts the governor and the applications on every run. In baseline memgov only observes;
in managed, memgov's QNX rules and the host planner are in control. The difference is therefore the
effect of **the whole management stack**, not of OpenAI alone, and no paid AI request is made. The
scenario applications do not report the health format the AI controller needs, so the real `Ask AI
once` test uses the manual cache applications of step 3.

For a short, clear capacity comparison, run `The same OTA verification inside a 2 MiB budget` in each
mode. It keeps the same file, the same CRC and all bytes processed, and compares memory and processing
time. That saving comes from memgov's fixed budget. Show the mode, the result and the graphs on video,
and keep failed runs labelled as such.

Scenarios use their own governor configuration. To repeat the manual cache and AI session of step 3
after a scenario, restart memgov on `memgov-multi.conf` (step 1).

## Stopping and records

`~/memgov-lab/manual-lab.sh stop` ends the applications and the load. Press `Ctrl+C` in the Studio
window: memgov's lease expires and host control is released. Studio telemetry is saved in
`sessions\<UTC>-manual\`, and the evidence for each API request in `sessions\manual-api\`. API calls
and candidate validation are recorded separately from confirmed application. Copy target `/tmp` logs
before stopping a QEMU guest (`scripts\qemu-target.ps1 stop -Name <name>`) if you need them.

## Manual-path check (2026-12-08, host date)

This check ran with the earlier Python launchers and a QEMU image built from an external template;
both have since been retired (2026-12-12), and the folders below were local to that run.

38 Windows launcher and adapter tests and 59 Studio release tests passed (one test ignored, as
before). On the snapshot VM we checked SSH, the class and health reports of the three applications,
the return from LOW to OK after a 600 MiB load, the browser graphs, and the lease release when
Planning is turned off. No API request was made at start. One explicit request returned a valid
candidate in 3,812 ms (958 tokens) and was rejected with `no_meaningful_improvement`: it is not a case
of AI applying a policy or saving memory.

The same Studio's Scenario battery path also completed this comparison:

| Scenario | baseline | managed |
| --- | ---: | ---: |
| OTA budget: private memory | 8,949,760 B | 1,282,048 B |
| OTA budget: bytes processed / CRC32 | 8,388,645 / 3953109707 | 8,388,645 / 3953109707 |
| Cockpit: frames lost to memory | 1,726 | 0 |
| Cockpit: time at CRITICAL | 31.50 s | 0 s |

Both managed runs met all of their scenario's expectations. The baseline runs are recorded as the
comparison, so their `pass` does not mean there was no memory shortage. These numbers are the effect
of management, fixed budget, QNX rules and solver included, not of OpenAI. The Windows-side records are
`measurements/manual-studio/20261209-000441-ota-budget-baseline`, `20261209-000505-ota-budget-managed`,
`20261209-000529-cockpit-baseline` and `20261209-000647-cockpit-managed` (folder times are UTC). The
manual path working does not mean the remaining RPC issue of the full 30-job campaign is solved.
