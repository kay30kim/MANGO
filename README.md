<img src="docs/img/mango-mark.svg" width="96" alt="MANGO logo">

# MANGO

**Memory governance for QNX 8.0.**

MANGO lends idle RAM to the applications that can use it and takes it back, verified, before a critical application needs it. It is a native QNX resource manager (`/dev/memgov`) with no kernel changes. MANGO was developed under the name *memgov*, which survives in the device node, the C API (`memgov_*`) and the recorded data. The standalone build is called MANGO: `./mango` starts the whole stack on the target.

On a QNX 8.0 laptop (AMD Ryzen 5 3500U), with synthetic workloads:

| Test | Without MANGO | With MANGO |
|---|---:|---:|
| Cluster frames lost to memory (stress test) | 1,733 | **0** |
| Mean RAM of a six-program cockpit over an eight-minute drive | static partitions | **264 MiB (8.15 %) less**, all six uploads completed |

Limits and admission decisions do not reserve RAM or guarantee deadlines. See [limitations](docs/reference.md#limitations).

## The problem

A delivery van stops. Its log uploader starts compressing data and needs about 710 MiB just as the driver shifts into reverse. Static partitions reserve memory for the worst case, so RAM sits idle while the van moves. Sharing that memory keeps more of it useful, but an allocation can then fail exactly when the camera needs a frame buffer. MANGO shares the memory and still protects the camera.

## How it works

MANGO has three components:

| Component | Runs on | Programs |
|---|---|---|
| **MANGO Target** | QNX 8.0 | `mango-rm` (the `/dev/memgov` resource manager), `mango-guard`, `mango-supervisor` and `mango-agent`, the launcher `mango`, `mangoctl` |
| **MANGO Host** (optional) | a PC, or the target itself | `mango-host`: headless solver, recorder and fallback ladder, with an HTTP API |
| **MANGO Studio** (optional) | a PC browser | `mango-studio`: the web UI; it only talks to a MANGO Host |

![MANGO architecture: applications, /dev/memgov, procnto, guard, supervisor, and the optional Host and Studio](docs/img/architecture.svg)

- **Enforce.** The [resource manager](src/memgov/memgov.c) uses `resmgr_attach`, a fixed-priority channel and `procmgr_value_notify_add`. It sets `RLIMIT_FREEMEM` tiers and `RLIMIT_DATA` caps with `prlimit`, so QNX itself refuses allocations beyond them.
- **Reclaim, verified.** A [client](src/libmemgov/libmemgov.h) can ask for memory before allocating. MANGO holds the reply, asks donors to release via `MsgDeliverEvent`, and credits the smaller of the reported release and the measured private-memory drop.
- **Learn.** The [supervisor](src/supervisor/memgov_supervisor.c) mines recurring demand. A candidate rule must pass replay and shadow mode before it is active. The [recorded rule](docs/sessions/sdv/sdv-20261212-150411-rules/kb/ruleset.mgr) asks navigation to release 710 MiB when the uploader starts.
- **Recover.** The [guard](src/memgov/memgov_guard.c) restarts a failed manager. A CRC-protected journal in `/dev/shmem` keeps the original limits until reboot.
- **Optimize.** [MANGO Host](host/memgov-studio/) forecasts demand every five seconds and solves a mixed-integer program with HiGHS (a tier per class, a budget per eligible process). One Host session manages one target; memory is never moved between machines. It runs headless, on a PC over SSH or with `--local` on the target, and serves an HTTP API that needs a bearer token off loopback. MANGO Studio is a separate program that shows that API in a browser.

![Deployment: one host PC with one MANGO Host session per QNX target over industrial Ethernet, and an optional strategic AI model reached by each supervisor](docs/img/deployment.svg)

Everything the target needs to protect critical applications runs locally. MANGO Host, Studio, the Internet and a language model are optional. The model, if enabled, only diagnoses unresolved failures and proposes rules; it never sets limits ([details](docs/ai-strategic-only.md)). A live model call from the target is not yet verified; it is tested with mock and replay providers.

## Results

### Simulated delivery-van drive

Six cockpit programs ran on the laptop over an eight-minute route with six stops, six uploads and six reversing manoeuvres, sharing a 4,114 MiB budget.

| Policy on the same route | Mean domain RAM¹ | Saved vs. static | Route cache hits | Uploads | Rear view within 2 s |
|---|---:|---:|---:|---:|---:|
| [Static partitions](docs/sessions/sdv/sdv-20261212-151246-static/summary.json) | 3,236.35 MiB | reference | 29.9% | 6/6 | 6/6 |
| [Reactive MANGO](docs/sessions/sdv/sdv-20261212-144605-memgov/summary.json) | 2,876.68 MiB | 360 MiB (11.11%) | 86.4% | 5/6 | 6/6 |
| [MANGO with a learned rule](docs/sessions/sdv/sdv-20261212-150411-rules/summary.json) | 2,972.63 MiB | **264 MiB (8.15%)** | **89.3%** | **6/6** | **6/6** |

¹ Whole-machine usage minus the simulated reservation. Each row links to the first of two runs on route seed 7. Including the reservation, the saving is 4.22% of whole-machine usage. [Method, repeats and limitations](docs/sdv-experiment.md).

Reactive control saved the most RAM but missed one upload. The learned rule completed all six.

On a second route (seed 99), reactive control completed 4/6 uploads with 31 uploader allocation failures; the [rule learned on seed 7](docs/sessions/sdv/sdv-20261212-180004-rules-heldout-hardened/summary.json) completed 6/6 with none. In a [separate run](docs/sessions/sdv/sdv-20261212-180839-learn-disconnect-t200/) we stopped the supervisor and agent at 200 s: the resource manager kept applying the rule locally, with 6/6 uploads and 6/6 rear views. Each seed 99 test ran once.

### Cluster stress test

A cluster allocates a frame buffer while other processes leak or spike. The table counts frames lost to failed allocations.

| Platform | Observe only | Enforce |
|---|---:|---:|
| [QNX x86_64, AMD laptop](docs/sessions/baremetal-amd/cockpit-report.md) | 1,733 | **0** |
| [QNX Arm64, QEMU](docs/sessions/qemu-aarch64/cockpit-report.md) | 1,711 | **0** |

In a [capacity sweep](docs/sessions/ram-sweep/capacity.md), a different workload in QEMU, the smallest guest that still met the contract went from 768 MiB (static) to 512 MiB (adaptive).

### Latency cost

The [latency benchmark](docs/latency-benchmark.md) ran a 60 fps renderer and three cache services with MANGO off and on: three alternating 30 s trials on the laptop. Mean request p99 was 570.8 µs off and 542.7 µs on. The ranges overlap, so the difference is noise, and no renderer frame was missed. MANGO shrinks the caches on purpose, which cost up to 4.5% of cache hits.

## Try it

### Replay the evidence without QNX

On Windows, from the repository root, with MinGW-w64 GCC/G++ and CMake (the first build downloads HiGHS):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-host.ps1
Start-Process .build\studio\mango-host.exe 'replay docs\sessions\battery\cockpit-managed --speed 2'
.build\studio\mango-studio.exe --open
```

The build also runs the MANGO Host tests and 10 C/C++ suites. `mango-host` serves the replay on `127.0.0.1:7340`; `mango-studio` opens the UI in the browser on `127.0.0.1:7341` and relays to it. Watch free RAM as a media indexer leaks, and the decisions applied once an OTA request arrives at 25 s.

![MANGO Studio showing the managed cockpit run](docs/img/mango-studio.png)

To regenerate the drive table from the recorded traces:

```powershell
$runs = 'docs\sessions\sdv'
.build\studio\mango-host.exe sdv-report --no-write "$runs\sdv-20261212-151246-static" "$runs\sdv-20261212-144605-memgov" "$runs\sdv-20261212-150411-rules"
```

### Run on QNX

Install QNX SDP 8.0, QEMU and OpenSSH, and follow the [image prerequisites](image/README.md). Then:

```powershell
powershell -ExecutionPolicy Bypass -File image\build-image.ps1 -Build -Validate
powershell -ExecutionPolicy Bypass -File scripts\demo.ps1
```

`demo.ps1` boots a private x86_64 guest, deploys MANGO, runs the integration checks, compares the stress test with enforcement off and on, simulates controller hangs and checks a restart. The report is `sessions\demo-<stamp>\demo-report.md`.

For your own target, use `scripts\deploy.ps1 -HostAddress <target>` or the [MANGO standalone bundle](docs/standalone.md), and watch it live:

```powershell
.build\studio\mango-host.exe live --host <target> --no-optimizer --record manual
.build\studio\mango-studio.exe --open     # in a second terminal
```

To run the Host on the target itself, use `mango-host live --local`. To reach a Host on another PC, forward its port with `ssh -L 7340:127.0.0.1:7340`, or bind it to another address with `MANGO_TOKEN` set and start Studio with `--host-url` and the same token.

On Linux or macOS, source the QNX SDP 8.0 environment and use the [Makefile](Makefile): `make qnx`, `make qnx ARCH=aarch64le`, `make test`. See also the [interactive demo](docs/manual-demo.md).

### Run a test by hand

From the repository root, on an idle QNX target with root SSH:

```powershell
.\scripts\run-test.ps1 `
  -Target qnx-amd.local `
  -MangoMode both `
  -TestScripts scripts/target/test-cluster.sh
```

The [test runner](docs/test-runner.md) cross-compiles, copies the binaries to the target, runs the script with MANGO off and on, and brings the results back. `-MangoMode` takes `off`, `on` or `both` (alternating order); add `-Trials 3` to repeat, `-TestArgs 10` to pass arguments, or several scripts to `-TestScripts`.

## Tests

| Run | Result | Duration |
|---|---|---:|
| Windows host | 10 C suites and 72 Studio cases passed | 19.21 s, excluding compilation |
| QNX 8.0 on the AMD laptop | 65 integration, 99 standalone and 53 advisor checks passed | 3 min 34 s, prebuilt binaries |
| Latency A/B | passed, p99 within noise | about 5 min |
| Scenario battery | 10 scenarios, 15 runs | 13 min 35 s of workload plus setup |

Runners: `scripts\test-memgov.ps1` (functional), `scripts\run-battery.ps1` (scenarios), `scripts\test-latency.ps1` (latency). The [test inventory](docs/test-inventory.md) lists what each suite checks.

## Repository

- [`src/memgov`](src/memgov/), [`src/libmemgov`](src/libmemgov/): resource manager, guard and client library.
- [`src/supervisor`](src/supervisor/), [`src/agent`](src/agent/), [`src/runtime`](src/runtime/): rule learning, local solver and the `mango` launcher.
- [`host/memgov-studio`](host/memgov-studio/): Studio (C++17, HiGHS): optimization, recording, replay, reports.
- [`src/sdv`](src/sdv/), [`image`](image/), [`docs/sessions`](docs/sessions/): cockpit workloads, QNX image recipes and recorded runs.

Further reading: [architecture](docs/architecture.md), [control protocol](docs/protocol.md), [QNX API walkthrough](docs/reference.md#how-it-uses-qnx), [bare-metal review](docs/qnx-review.md).

Released under the [MIT License](LICENSE).
