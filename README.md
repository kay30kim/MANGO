<img src="docs/img/mango-mark.svg" width="96" alt="MANGO logo">

# MANGO

Adaptive memory management for QNX 8.0.

MANGO is a QNX resource manager. It lets applications use RAM that other applications are not using, and takes it back, verified, before a critical application needs it. It uses stock QNX 8.0 interfaces and needs no kernel changes.

Measured on an AMD laptop running QNX 8.0, with synthetic workloads:

| | Baseline | With MANGO |
|---|---:|---:|
| Cluster frames lost to failed allocations (stress test) | 1,733 (MANGO observing only) | **0** |
| Mean RAM of a six-program cockpit over an eight-minute simulated drive | 3,236 MiB (static partitions) | **2,973 MiB** (8.15% less, with a learned rule) |

In the second test all six uploads finished and the rear-view image appeared within 2 s on every reversing manoeuvre. MANGO does not reserve RAM or guarantee deadlines; see [Limitations](#limitations).

## The problem

A delivery van stops and its log uploader starts compressing, which needs about 710 MiB. Just as the driver shifts into reverse, the rear-view camera needs a frame buffer. Static partitions reserve the worst case for every program, so most of that RAM sits idle while the van drives. Sharing it removes the waste, but an allocation can then fail at the worst moment. MANGO shares the RAM and protects the camera's allocations.

## How it works

| Component | Runs on | Programs |
|---|---|---|
| **MANGO Target** | QNX 8.0 | `mango-rm` (the `/dev/memgov` resource manager), `mango-guard`, `mango-supervisor`, `mango-agent`, the launcher `mango`, `mangoctl` |
| **MANGO Host** (optional) | a PC, or the target itself | `mango-host`: headless solver, recorder and fallback ladder, with an HTTP API |
| **MANGO Studio** (optional) | a PC browser | `mango-studio`: the web UI, which only talks to a MANGO Host |

![MANGO architecture: applications, /dev/memgov, procnto, guard, supervisor, and the optional Host and Studio](docs/img/architecture.svg)

On the target:

| Part | What it does |
|---|---|
| Enforce ([`memgov.c`](src/memgov/memgov.c)) | Registers `/dev/memgov` with `resmgr_attach` and watches memory with `procmgr_value_notify_add`. Sets `RLIMIT_FREEMEM` tiers and `RLIMIT_DATA` caps with `prlimit`, so the kernel itself refuses allocations beyond them. |
| Reclaim ([`libmemgov`](src/libmemgov/libmemgov.h)) | A client can ask for memory before it allocates. MANGO holds the reply, asks donors to release memory with `MsgDeliverEvent`, and credits the smaller of the reported release and the measured drop in the donor's private memory. |
| Learn ([`mango-supervisor`](src/supervisor/memgov_supervisor.c)) | Mines recurring demand into rules. A candidate rule must pass replay and a shadow period before it goes live. The [recorded rule](docs/sessions/sdv/sdv-20261212-150411-rules/kb/ruleset.mgr) tells navigation to release 710 MiB when the uploader starts. |
| Recover ([`mango-guard`](src/memgov/memgov_guard.c)) | Restarts a failed manager. A CRC-protected journal in `/dev/shmem` keeps the original limits until reboot. |

Programs that never link the client library are still governed by the tiers and caps. Programs that do link it use a header-only C API:

```c
memgov_client_t c;
if (memgov_connect(&c, "nav-cache") == 0) {          // harmless if MANGO is not running
    if (memgov_wait(&c, 100) >= MEMGOV_LEVEL_LOW) {  // sleeps up to 100 ms, wakes on a warning
        drop_caches();
        memgov_report(&c, released, 0, NULL, NULL);
    }
}
```

MANGO Host forecasts demand every five seconds and solves a mixed-integer program with HiGHS that picks a tier for each class and a budget for each eligible process. A Host session manages one target, and memory is never moved between machines. The Host runs headless, on a PC over SSH or on the target with `--local`. Its HTTP API needs a bearer token off loopback. MANGO Studio is a separate browser UI for that API.

![Deployment: one host PC with one MANGO Host session per QNX target over industrial Ethernet, and an optional strategic AI model reached by each supervisor](docs/img/deployment.svg)

Everything the target needs to protect critical applications runs on the target. The Host, Studio, the network and a language model are optional. The model only diagnoses unresolved failures and proposes rules, and never sets a limit ([details](docs/ai-strategic-only.md)).

## Results

### Simulated delivery-van drive

Six cockpit programs ran on the laptop over an eight-minute route with six stops, six uploads and six reversing manoeuvres, sharing a 4,114 MiB budget.

| Policy on the same route | Mean domain RAM¹ | Saved vs. static | Route cache hits | Uploads | Rear view within 2 s |
|---|---:|---:|---:|---:|---:|
| [Static partitions](docs/sessions/sdv/sdv-20261212-151246-static/summary.json) | 3,236.35 MiB | reference | 29.9% | 6/6 | 6/6 |
| [Reactive MANGO, 8% reserve](docs/sessions/sdv/sdv-20261212-144605-memgov/summary.json) | 2,876.68 MiB | 360 MiB (11.11%) | 86.4% | 5/6 | 6/6 |
| [Reactive MANGO, 15% reserve](docs/sessions/sdv/sdv-20261215-131118-memgov-reactive-test-s7-r1/summary.json) | 2,666.81 MiB | 570 MiB (17.60%) | 54.0% | 6/6 | 6/6 |
| [MANGO with a learned rule](docs/sessions/sdv/sdv-20261212-150411-rules/summary.json) | 2,972.63 MiB | **264 MiB (8.15%)** | **89.3%** | **6/6** | **6/6** |

¹ Whole-machine usage minus the simulated reservation. Each row links to the first of two runs on route seed 7. Including the reservation, the saving is 4.22% of whole-machine usage for the learned rule. [Method, repeats and limitations](docs/sdv-experiment.md).

Reactive control with the default 8% map-cache reserve missed one upload. With a 15% reserve it completed all six uploads in all four runs that finished (two routes, two runs each), at the price of a smaller route cache. The learned rule completed all six and kept the cache hits at 89.3%. [Why the reserve matters, and the discarded run](docs/sdv-experiment.md#7-reactive-mango-with-a-larger-reserve-completes-every-upload).

Two more tests, each run once:

- On a second route (seed 99), reactive control completed 4/6 uploads with 31 uploader allocation failures. The [rule learned on seed 7](docs/sessions/sdv/sdv-20261212-180004-rules-heldout-hardened/summary.json) completed 6/6 with none.
- In a [run where we stopped](docs/sessions/sdv/sdv-20261212-180839-learn-disconnect-t200/) the supervisor and agent at 200 s, the resource manager kept applying the rule locally: 6/6 uploads and 6/6 rear views.

### Cluster stress test

A cluster allocates a frame buffer while other processes leak or spike. The table counts frames lost to failed allocations.

| Platform | Observe only | Enforce |
|---|---:|---:|
| [QNX x86_64, AMD laptop](docs/sessions/baremetal-amd/cockpit-report.md) | 1,733 | **0** |
| [QNX Arm64, QEMU](docs/sessions/qemu-aarch64/cockpit-report.md) | 1,711 | **0** |

In a [capacity sweep](docs/sessions/ram-sweep/capacity.md) with a different workload in QEMU, the smallest guest that still met the contract went from 768 MiB (static) to 512 MiB (adaptive).

### Latency cost

The [latency benchmark](docs/latency-benchmark.md) ran a 60 fps renderer and three cache services with MANGO off and on, in three alternating 30 s trials on the laptop, twice. Mean request p99 was 570.8 µs off and 542.7 µs on in the first run, 565.4 µs and 555.0 µs in the second. In both the ranges overlap, so we read the difference as noise, and with MANGO on no renderer frame was missed. MANGO shrinks the caches on purpose, which cost up to 4.5% of cache hits.

## Try it

### Replay the evidence without QNX

On Windows, from the repository root, with MinGW-w64 GCC/G++ and CMake (the first build downloads HiGHS):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-host.ps1
Start-Process .build\studio\mango-host.exe 'replay docs\sessions\battery\cockpit-managed --speed 2'
.build\studio\mango-studio.exe --open
```

The build also runs the Host tests and 10 C suites. `mango-host` serves the replay on `127.0.0.1:7340`. `mango-studio` opens the UI on `127.0.0.1:7341` and relays to it. You can watch free RAM fall as a media indexer leaks, then the decisions applied when an OTA request arrives at 25 s.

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

For your own target, use `scripts\deploy.ps1 -HostAddress <target>` or the [standalone bundle](docs/standalone.md), and watch it live:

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

The [test runner](docs/test-runner.md) cross-compiles, copies the binaries to the target, runs the script with MANGO off and on, and brings the results back. `-MangoMode` takes `off`, `on` or `both` (alternating order). Add `-Trials 3` to repeat, `-TestArgs 10` to pass arguments, or several scripts to `-TestScripts`.

## Tests

| Run | Result | Time |
|---|---|---:|
| Windows host: MANGO Host, Studio and 10 C suites | 67 Host and Studio tests and 10 C suites pass | 16.7 s, excluding compilation |
| QNX 8.0 on the AMD laptop | 83 integration, 126 standalone, 74 advisor and 465 session checks pass | 4 min 33 s, excluding the build |
| Latency A/B | passes in two runs, p99 within noise | 3 min 42 s |
| Reactive MANGO uploads | 6/6 uploads in 4 of 4 finished drives | about 10 min per drive |
| Scenario battery | 10 scenarios, 15 runs, every expectation passes | 18 min 53 s |

Runners: `scripts\test-memgov.ps1` (functional), `scripts\run-battery.ps1` (scenarios), `scripts\test-latency.ps1` (latency), `scripts\test-reactive.ps1` (reactive uploads). The [test inventory](docs/test-inventory.md) lists what each suite checks.

## Limitations

- The workloads are synthetic. Results come from one bare-metal AMD laptop and from QEMU guests, not from production applications or an automotive-qualified target.
- Limits and admission decisions do not reserve RAM or guarantee deadlines. Memory a process maps with `shm_open` does not appear in its private memory, so a per-process cap does not stop it; only the class tier does.
- The seed 99 route and the supervisor-disconnect run were each tested once.
- A live language-model call from the target is not verified. The supervisor is tested with mock and replay providers.
- MANGO Host on the target (`--local`) has run on x86_64 for short sessions only. Arm64 runs in QEMU, which gives no Arm timing.

The [full list](docs/reference.md#limitations) has more.

## Repository

- [`src/memgov`](src/memgov/), [`src/libmemgov`](src/libmemgov/): resource manager, guard and client library.
- [`src/supervisor`](src/supervisor/), [`src/agent`](src/agent/), [`src/runtime`](src/runtime/): rule learning, local solver and the `mango` launcher.
- [`host/memgov-studio`](host/memgov-studio/): MANGO Host and Studio (C++17, HiGHS): optimization, recording, replay, reports.
- [`src/sdv`](src/sdv/), [`image`](image/), [`docs/sessions`](docs/sessions/): cockpit workloads, QNX image recipes and recorded runs.

Further reading: [architecture](docs/architecture.md), [control protocol](docs/protocol.md), [QNX API walkthrough](docs/reference.md#how-it-uses-qnx), [bare-metal review](docs/qnx-review.md).

MANGO was developed under the name *memgov*. The old name remains in the device node `/dev/memgov`, the C API (`memgov_*`), environment variables, configuration and script names, the `host/memgov-studio` directory and the recorded sessions, which are kept as recorded.

Released under the [MIT License](LICENSE).
