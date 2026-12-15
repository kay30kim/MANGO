# memgov · Memory governance for QNX 8.0

**Don't buy more RAM. Govern the RAM you already ship.**

memgov is memory middleware for QNX. It lends idle memory to the applications that can use it and takes it back, verified, before a critical application needs it. It runs as a native QNX resource manager at `/dev/memgov` with no kernel changes. Standalone it ships as **MANGO**: one command, `./mango`, starts the whole stack on the target.

| On real QNX 8.0, AMD x86-64 laptop | Result |
|---|---|
| Cluster frames lost to memory (cockpit stress test) | **1,733 → 0** |
| RAM used by a six-program cockpit on an eight-minute drive | **8.15 % (264 MiB) less** than static partitions, and all six uploads completed |
| Supervisor and agent killed mid-drive | A learned rule kept running on the target: 6/6 uploads, 6/6 rear views |
| Request latency with memgov ON (3 trials) | p99 within noise of OFF, no renderer frames missed |

Synthetic workloads on one laptop. Allocation limits and admission decisions do not reserve RAM or guarantee deadlines. [Known limitations](docs/reference.md#limitations).

## Why it matters

A delivery van stops. Its log uploader starts compressing data and needs about **710 MiB** just as the driver shifts into reverse. Which application should give up memory?

Static partitions reserve space for the worst case even while the van is moving, so RAM sits idle. Sharing it lets navigation keep more map tiles, but an allocation can then fail just when the camera needs a frame buffer. memgov shares the memory and still protects the camera.

## How it works

```mermaid
flowchart LR
  subgraph T["QNX 8.0 target: always on, no network required"]
    A["Applications<br/>critical · normal · background"] -- "request / reclaim / grant" --> M["/dev/memgov<br/>resource manager"]
    K["procnto<br/>kernel limits"] -- "free-RAM triggers" --> M
    M -- "prlimit: tiers and caps" --> K
    G["memgov-guard + journal"] -. "restores limits after a crash" .-> M
    S["supervisor + agent<br/>local solver, rule learning"] -- "policy under a fenced lease" --> M
  end
  H["Studio (optional, on a PC)<br/>HiGHS MILP, record, replay"] -- "telemetry up, commands down" --> S
  AI["Strategic AI (optional)<br/>diagnoses failures only"] -.-> S
```

1. **Protect the cluster.** The [resource manager](src/memgov/memgov.c) uses `resmgr_attach`, a fixed-priority dispatch channel and `procmgr_value_notify_add`. It sets `RLIMIT_FREEMEM` tiers and `RLIMIT_DATA` caps through `prlimit`. QNX enforces the limits on every allocation.
2. **Make room, verified.** A [cooperative client](src/libmemgov/libmemgov.h) can ask for memory before allocating. The manager defers its reply, asks donors to release memory via `MsgDeliverEvent`, and credits the smaller of the reported release and the measured private-memory drop. Shared mappings earn no credit.
3. **Anticipate the next stop.** The [supervisor](src/supervisor/memgov_supervisor.c) learns recurring demand, replays a candidate rule and observes it in shadow mode before activation. The [recorded rule](docs/sessions/sdv/sdv-20261212-150411-rules/kb/ruleset.mgr) asks navigation to release 710 MiB when the uploader starts.
4. **Recover after a crash.** The [guard](src/memgov/memgov_guard.c) monitors the manager. A CRC-protected journal in `/dev/shmem` preserves the original limits across process crashes until reboot.
5. **Optimize from a PC, optionally.** [Studio](host/memgov-studio/) forecasts demand every five seconds and solves a mixed-integer program with HiGHS: a tier per class and a budget per eligible process. It also records, replays and reports sessions. One Studio session manages one target. RAM is never moved between machines, and there is no fleet-wide optimizer.

### What needs what

| Mode | Internet | Studio PC | AI | What still works |
|---|:---:|:---:|:---:|---|
| Standalone target | no | no | no | Kernel limits, verified reclaim, guard, local solver and installed learned rules |
| Target + Studio | no | LAN | no | Adds HiGHS optimization, recording, replay and reports |
| + strategic AI | only for a cloud model | optional | optional | The supervisor may diagnose unresolved failures and propose rules. Every rule must pass grammar, safety, replay and shadow tests before it is active |

The AI never sets caps, tiers or commands. Studio uses deterministic MILP, and the tactical advisor is retired ([architecture and validation](docs/ai-strategic-only.md)). A live model call from the QNX target is not yet verified; the paths are tested with mock and replay providers.

## Results

### What changed in the simulated drive

We ran six cockpit programs on a physical AMD Ryzen 5 3500U laptop running QNX 8.0. An eight-minute route included six stops, six uploads and six reversing manoeuvres. The instrument cluster, rear view, navigation, voice assistant, OTA verifier and uploader shared a **4,114 MiB** memory budget.

| Policy on the same route | Mean domain RAM¹ | Saved vs. static | Route cache hits | Uploads completed | Rear view within 2 s |
|---|---:|---:|---:|---:|---:|
| [Static partitions](docs/sessions/sdv/sdv-20261212-151246-static/summary.json) | 3,236.35 MiB | Reference | 29.9% | 6/6 | 6/6 |
| [Reactive memgov](docs/sessions/sdv/sdv-20261212-144605-memgov/summary.json) | 2,876.68 MiB | 360 MiB (11.11%) | 86.4% | 5/6 | 6/6 |
| [memgov with a learned rule](docs/sessions/sdv/sdv-20261212-150411-rules/summary.json) | 2,972.63 MiB | **264 MiB (8.15%)** | **89.3%** | **6/6** | **6/6** |

¹ Domain RAM equals whole-machine usage minus the simulated reservation (`memory.used_mean_mib - memory.carveout_mean_mib` in each report). We round each value and the savings independently. Each row links to the first of two runs on route seed 7. [Measurement method, repeats and limitations](docs/sdv-experiment.md)

Reactive control saved the most RAM but missed one upload. The learned rule completed all six while using **8.15% less domain RAM (264 MiB)** than static partitions. Including the reservation, the same saving is **4.22% of whole-machine RAM usage** (6,245.12 to 5,981.40 MiB). The route planner found nearly three times as many of its requested tiles in cache.

### What happens if the controllers disappear?

On a second route (seed 99), [reactive control](docs/sessions/sdv/sdv-20261212-175131-memgov-heldout-hardened/summary.json) completed 4/6 uploads and recorded 31 uploader allocation failures. [The rule learned on seed 7](docs/sessions/sdv/sdv-20261212-180004-rules-heldout-hardened/summary.json) completed 6/6 with zero failures.

In a [separate run](docs/sessions/sdv/sdv-20261212-180839-learn-disconnect-t200/), we stopped both the supervisor and agent at **200 seconds**. The resource manager kept running the rule locally. All six uploads completed, all six rear views met the two-second target, and the system recorded zero LOW pressure episodes.

Each seed 99 test ran once with the same uploader and stop cadence. These are synthetic workloads on one laptop. The two-second check measures simulated first-frame latency and does not establish vehicle certification.

### Bare metal and QEMU

A separate stress test forces an instrument cluster to allocate a frame buffer while other processes leak or spike. The table counts frames lost specifically to failed allocations.

| Platform | Observe only | Enforce |
|---|---:|---:|
| [QNX x86_64 on AMD hardware](docs/sessions/baremetal-amd/cockpit-report.md) | 1,733 | **0** |
| [QNX Arm64 in QEMU](docs/sessions/qemu-aarch64/cockpit-report.md) | 1,711 | **0** |

The [capacity sweep](docs/sessions/ram-sweep/capacity.md) tests a different workload. Its smallest passing guest went from 768 MiB with fixed budgets to 512 MiB with adaptive control.

### Does governing memory cost latency?

The [latency A/B benchmark](docs/latency-benchmark.md) ran a 60 fps renderer and three cache services with memgov off and on, three alternating trials of 30 seconds each, on the AMD laptop. The mean request p99 was **570.8 µs off and 542.7 µs on**. The ranges overlap, so the difference is noise, and neither condition missed a renderer frame. memgov trims the caches on purpose, which cost up to 4.5% of the cache hits.

## Try it

### 1. Replay the evidence without QNX

On Windows, use PowerShell from the repository root with MinGW-w64 GCC/G++ and CMake. The first build downloads HiGHS.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-host.ps1
$runs = 'docs\sessions\sdv'
.build\studio\memgov-studio.exe sdv-report --no-write `
  "$runs\sdv-20261212-151246-static" `
  "$runs\sdv-20261212-144605-memgov" `
  "$runs\sdv-20261212-150411-rules"
```

The host build also runs 72 Studio tests and 10 C/C++ suites. Compare the upload counts and route cache hit rates with the [results table](#what-changed-in-the-simulated-drive). [Replay the controller failure](docs/sessions/sdv/README.md) with the same executable.

Watch the recorded cockpit stress test in your browser at twice the recorded speed:

```powershell
.build\studio\memgov-studio.exe replay docs\sessions\battery\cockpit-managed --speed 2 --open
```

Watch free RAM as the media indexer leaks and the navigation cache grows. At 25 seconds of recorded time, an OTA request arrives. Follow the pressure level and the decisions applied to each process, then compare the [baseline](docs/sessions/battery/cockpit-baseline/summary.json) and [managed](docs/sessions/battery/cockpit-managed/summary.json) reports.

![memgov Studio showing the managed cockpit run](docs/img/memgov-studio.png)

### 2. Run a live QNX demo

Install QNX SDP 8.0, QEMU and OpenSSH alongside the host tools. Follow the [image prerequisites](image/README.md) to obtain the BSP and configure SSH keys. Build the image once, then run the demo.

```powershell
powershell -ExecutionPolicy Bypass -File image\build-image.ps1 -Build -Validate
powershell -ExecutionPolicy Bypass -File scripts\demo.ps1
```

The script boots a private x86_64 guest, deploys memgov, runs integration checks, compares the cockpit stress test with enforcement off and on, simulates controller hangs and checks a restart. Open `sessions\demo-<stamp>\demo-report.md`. The delivery-van experiment uses a [separate harness](scripts/run-sdv.ps1).

### 3. Use your own QNX target

Deploy with `scripts\deploy.ps1 -HostAddress <target>`, or copy the [MANGO standalone bundle](docs/standalone.md) and run `./mango`. To watch a live target:

```powershell
.build\studio\memgov-studio.exe live --host <target> --no-optimizer --record manual --open
```

Studio prints the browser address (normally `http://127.0.0.1:8765/`). Start the manual workloads from the [interactive demo](docs/manual-demo.md) and watch each process grow or release RAM. On Linux or macOS, source the QNX SDP 8.0 environment and use the [Makefile](Makefile): `make qnx`, `make qnx ARCH=aarch64le`, `make test`.

[Toolchains and deployment](docs/reference.md#build-and-run) · [Arm64 image](image/qemu-aarch64/)

## Tests

| Test run | Result | Duration |
|---|---|---:|
| Windows host | 10 C suites plus 72 Studio cases passed | 19.21 s excluding compilation |
| QNX 8.0 on AMD hardware | 65 integration, 99 standalone and 53 advisor checks passed | 3 min 34 s with prebuilt binaries |
| Latency A/B on AMD hardware | PASS: p99 with memgov within noise of OFF, no renderer frames missed | about 5 min |
| Scenario battery | 10 scenarios across 15 runs | 13 min 35 s of configured workload plus setup |

### Run a test by hand

From the repository root, on an idle QNX target with root SSH. The [general test runner](docs/test-runner.md) cross-compiles, copies the binaries to the target, runs your script with memgov off and on, and brings the results back:

```powershell
.\scripts\run-test.ps1 `
  -Target qnx-amd.local `
  -MangoMode both `
  -TestScripts scripts/target/test-cluster.sh
```

`-MangoMode off|on|both` selects the condition, and `both` alternates the order. Add `-Trials 3` to repeat, `-TestArgs 10` to pass arguments to the script, or several scripts to `-TestScripts` to run them in turn. The other runners are listed below.

Each target test follows the same path: build with `scripts\build-qnx.ps1`, copy with `scp`, run over `ssh`, bring the results back. Run any of them with `scripts\test-memgov.ps1` (functional), `scripts\run-battery.ps1` (scenarios) or `scripts\test-latency.ps1` (latency), or any script of your own with `scripts\run-test.ps1`. The [latency benchmark guide](docs/latency-benchmark.md) walks through the whole PC-to-QNX path, and the [test inventory](docs/test-inventory.md) lists what each suite checks, timings for each Studio case, all 217 recorded target checks and the duration of each scenario.

## For reviewers

| Criterion | Where to look |
|---|---|
| Technological implementation | [Resource manager](src/memgov/memgov.c), [verified reclaim protocol](docs/protocol.md), [architecture](docs/architecture.md), [bare-metal review and overhead](docs/qnx-review.md) |
| QNX-specific technology | `resmgr_attach`, `_NTO_CHF_FIXED_PRIORITY`, `procmgr_value_notify_add`, `prlimit`, `MsgDeliverEvent`, `procmgr_ability`: [API walkthrough](docs/reference.md#how-it-uses-qnx) |
| Design and fault tolerance | [Failure domains and recovery](docs/qnx-review.md), [standalone runtime](docs/standalone.md), the [200 s controller-kill run](docs/sessions/sdv/sdv-20261212-180839-learn-disconnect-t200/) |
| Impact | [Delivery-van experiment](docs/sdv-experiment.md), [cockpit stress test](docs/sessions/baremetal-amd/cockpit-report.md), [capacity sweep](docs/sessions/ram-sweep/capacity.md) |
| AI and innovation | [Strategic AI only](docs/ai-strategic-only.md): failure-gated diagnosis, rule validation and persistent knowledge, all behind a deterministic safety gate |
| Reproducibility | [Test inventory](docs/test-inventory.md), [test audit](docs/test-audit.md), recorded [sessions](docs/sessions/) |

## What this repository contains

- [Target runtime](src/memgov/) and [client library](src/libmemgov/) for enforcing limits and requesting memory on QNX 8.0.
- [MANGO standalone runtime](docs/standalone.md): `./mango` starts memgov under the guard with the agent and the local supervisor, and `memgov-session` records, replays and serves the Studio screen without a host PC.
- [Supervisor](src/supervisor/) for learning when to reclaim memory and [Studio](host/memgov-studio/) for optimization, monitoring and replay.
- [Cockpit workloads](src/sdv/), [QNX image recipes](image/) and [recordings](docs/sessions/) for reproducing the experiments.

## Further reading

- [Architecture](docs/architecture.md), [QNX API walkthrough](docs/reference.md#how-it-uses-qnx) and [control protocol](docs/protocol.md)
- [Interactive Studio demo](docs/manual-demo.md), [live cockpit workload](docs/cockpit-live.md) and [optional AI advisor](docs/advisor/)
- [Test audit](docs/test-audit.md), [known limitations](docs/reference.md#limitations) and [recordings](docs/sessions/)
- [Hackathon checklist](docs/engineering-plan.md#hackathon-checklist) and [submission notes](docs/submission.md)

Released under the [MIT License](LICENSE).
