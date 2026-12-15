# memgov · Memory management for QNX 8.0

> **Current runtime:** [Strategic AI only — architecture and validation](docs/ai-strategic-only.md). Studio uses deterministic MILP; the QNX supervisor owns optional diagnostic AI and verified rule learning. Tactical advisor commands are retired. Earlier experiment and architecture descriptions are historical. ARM64 is cross-build verified; current physical regression is x86_64 only.

[Current architecture and bare-metal validation](docs/qnx-review.md) covers the direct local socket, policy fencing, recovery tests and measured overhead. Earlier benchmark tables describe their recorded builds. Allocation limits and admission decisions do not reserve RAM or guarantee deadlines.

## Motivation

A delivery van stops. Its log uploader starts compressing data and needs about **710 MiB** just as the driver shifts into reverse. Which application should give up memory?

Static partitions reserve space for the worst case even while the van is moving. Sharing that space lets navigation keep more map tiles, but an allocation can fail just when the camera needs a frame buffer.

In our [recorded drive](#what-changed-in-the-simulated-drive), memgov used **8.15% less RAM (264 MiB)** in the simulated cockpit domain than static partitions. All six uploads completed and the rear view appeared within two seconds at every stop.

## What this repository contains

**memgov lets the navigation cache lend RAM before the burst.** It runs as a QNX resource manager at `/dev/memgov`. It measures how much memory the cache actually released, protects the instrument cluster and rear view with kernel limits, and records each decision. The target can do this without a host, network connection or AI service.

- [Target runtime](src/memgov/) and [client library](src/libmemgov/) for enforcing limits and requesting memory on QNX 8.0.
- [MANGO standalone runtime](docs/standalone.md) for running the stack on QNX. Use `./mango` to start it and `memgov-session` to record, replay and serve the Studio screen without a host PC.
- [Supervisor](src/supervisor/) for learning when to reclaim memory and [Studio](host/memgov-studio/) for monitoring and replay.
- [Cockpit workloads](src/sdv/), [QNX image recipes](image/) and [recordings](docs/sessions/) for reproducing the experiments.

## Quick start

### Replay the evidence without QNX

Open the linked JSON reports directly, or regenerate the comparison from compressed traces and workload logs. On Windows, use PowerShell from the repository root with MinGW-w64 GCC/G++ and CMake. The first build downloads HiGHS.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-host.ps1
$runs = 'docs\sessions\sdv'
.build\studio\memgov-studio.exe sdv-report --no-write `
  "$runs\sdv-20261212-151246-static" `
  "$runs\sdv-20261212-144605-memgov" `
  "$runs\sdv-20261212-150411-rules"
```

The host build also runs 72 Studio tests and 10 C/C++ suites. Compare the upload counts and route cache hit rates with the [results table](#what-changed-in-the-simulated-drive). [Replay the controller failure](docs/sessions/sdv/README.md) with the same executable.

### Run a live QNX demo

Install QNX SDP 8.0, QEMU and OpenSSH alongside the host tools. Follow the [image prerequisites](image/README.md) to obtain the BSP and configure SSH keys. Build the image once, then run the demo.

```powershell
powershell -ExecutionPolicy Bypass -File image\build-image.ps1 -Build -Validate
powershell -ExecutionPolicy Bypass -File scripts\demo.ps1
```

The script boots a private x86_64 guest, deploys memgov, runs integration checks, compares the cockpit stress test with enforcement off and on, simulates controller hangs and checks a restart. Open `sessions\demo-<stamp>\demo-report.md`. The delivery-van experiment uses a [separate harness](scripts/run-sdv.ps1).

### Build and run

For Linux or macOS, source the QNX SDP 8.0 environment and use the [Makefile](Makefile).

```sh
source ~/qnx800/qnxsdp-env.sh
make qnx
make qnx ARCH=aarch64le
make test
```

[Toolchains and deployment](docs/reference.md#build-and-run) · [Interactive Studio demo](docs/manual-demo.md) · [Standalone runtime](docs/standalone.md) · [Arm64 image](image/qemu-aarch64/)

## How to observe memgov

### Watch a recorded cockpit run

After the host build, open the managed stress test in your browser at twice the recorded speed.

```powershell
.build\studio\memgov-studio.exe replay docs\sessions\battery\cockpit-managed --speed 2 --open
```

1. Watch free RAM as the media indexer leaks memory and the navigation cache grows.
2. At 25 seconds of recorded time, look for the OTA request. Follow the pressure level and the decisions applied to individual processes.
3. Compare the [baseline](docs/sessions/battery/cockpit-baseline/summary.json) and [managed](docs/sessions/battery/cockpit-managed/summary.json) reports. Check frames lost to allocation failures separately from late frames.

![memgov Studio showing the managed cockpit run](docs/img/memgov-studio.png)

### Watch a live QNX target

Follow the [manual setup](docs/manual-demo.md) to deploy memgov and start the guard. Replace `<target>` with the SSH host and run this in a second PowerShell window.

```powershell
.build\studio\memgov-studio.exe live --host <target> --no-optimizer --record manual --open
```

Studio prints the browser address (normally `http://127.0.0.1:8765/`). Start the manual workloads and watch each process grow or release RAM. Press Ctrl+C in the Studio window to finish recording. For the automated QEMU demo, use the generated `demo-report.md`.

## What changed in the simulated drive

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

## Test coverage and timing

| Test run | Result | Duration |
|---|---|---:|
| Windows host | 10 C suites plus 72 Studio cases passed | 19.21 s excluding compilation |
| QNX 8.0 on AMD hardware | 65 integration, 99 standalone and 53 advisor checks passed | 3 min 34 s with prebuilt binaries |
| Scenario battery | 10 scenarios across 15 runs | 13 min 35 s of configured workload plus setup |

The [test inventory](docs/test-inventory.md) lists what each suite checks, timings for each Studio case, all 217 recorded target checks and the duration of each scenario.

## How it uses QNX

1. **Protect the cluster.** The [resource manager](src/memgov/memgov.c) uses `resmgr_attach`, a fixed-priority dispatch channel and `procmgr_value_notify_add`. It sets `RLIMIT_FREEMEM` tiers and `RLIMIT_DATA` caps through `prlimit`. QNX enforces the limits on allocation.
2. **Make room.** A [cooperative client](src/libmemgov/libmemgov.h) can request memory before allocating. The manager defers its reply, asks donors to release memory via `MsgDeliverEvent`, and credits the smaller of the reported release and measured private-memory drop. Shared mappings earn no credit.
3. **Anticipate the next stop.** The [supervisor](src/supervisor/memgov_supervisor.c) learns recurring demand, replays a candidate and observes it in shadow mode before activation. The [recorded rule](docs/sessions/sdv/sdv-20261212-150411-rules/kb/ruleset.mgr) asks navigation to release 710 MiB when the uploader starts.
4. **Recover after a crash.** The [guard](src/memgov/memgov_guard.c) monitors the manager. A CRC-protected journal in `/dev/shmem` preserves original limits across process crashes. It lasts until reboot.

[Studio](host/memgov-studio/) adds recording, replay and budget optimization. The [optional AI advisor](docs/advisor/) can propose changes. The delivery-van rule came from the local demand history.

## Further reading

- [Architecture](docs/architecture.md), [QNX API walkthrough](docs/reference.md#how-it-uses-qnx) and [control protocol](docs/protocol.md)
- [Test audit](docs/test-audit.md), [known limitations](docs/reference.md#limitations) and [recordings](docs/sessions/)
- [Hackathon checklist](docs/engineering-plan.md#hackathon-checklist) and [submission notes](docs/submission.md)

Released under the [MIT License](LICENSE).
