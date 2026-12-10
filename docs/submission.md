# Devpost submission notes

Deadline: **December 15, 2026, 2:00 pm Eastern Time** (Official Rules §1).

## Category

The form takes exactly one category. A project can also win one bonus prize and the Community Choice prize.

| Category | Fit | Notes |
|---|---|---|
| **Automotive & Mobility** (recommended) | memgov is a runtime component for software-defined vehicles, and the demo is a digital cockpit | Strongest "Potential Impact" case: a concrete, safety-relevant problem in QNX's primary market |
| Developer Tooling & Host Tools | memgov studio (record, replay, report, verify, offline optimizer, `forecast-bench`, PLMS export) and `memgovctl` | Also strong, but the core innovation is a real-time QNX runtime service |
| Low-level Software | Not eligible: requires Driver Development Kit (DDK), and memgov deliberately uses no DDK | |

**Bonus target: Best Use of QNX-specific Technologies.** Official rules highlight "native message passing,
resource managers, microkernel architecture, … real-time services, and security policies" — memgov is
built directly from all of them, plus a custom QNX 8.0 UEFI boot image (`image/`) and 64-bit Arm (`aarch64le`).

## Judging criteria (equally weighted) and evidence

| Criterion | Evidence |
|---|---|
| Technological Implementation | Hardened QNX resource manager (`/dev/memgov`) with `io_read`, `io_devctl`, `io_unblock` (`MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(EINTR)`), `MsgVerifyEvent`, `procmgr_value_notify_add`, `procmgr_event_notify_add`, `prlimit` (`RLIMIT_FREEMEM` + `RLIMIT_DATA`), held `_RESMGR_NOREPLY` admission grants with verified reclaim (`MsgDeliverEvent`, credit = observed private-memory drop), write-ahead CRC32 journal with `(PID, program, start_ns)` identity, `memgov-guard` (`TimerTimeout` + probe epoch), `memgov-agent` (`DCMD_PROC_MAPINFO` `/dev/shmem` orphan detection + CRC knowledge base), `memgov-supervisor` (portable C11), `memgov-identify` (CPUID + `pci_device_find`), HiGHS MILP solver (dominance-checked against warm start), custom BSP UEFI image (`image/`), cross-platform `Makefile`. **55/55** integration checks on bare-metal AMD Ryzen 5 3500U, **48/48** on VM/QEMU/Arm64 (`aarch64le`), **10/10** battery scenarios, **91** Rust tests (HiGHS + `microlp`), **151** Python tests, 7 host C/C++ suites. |
| Design | One unified 4-layer architecture (`procnto` → `memgov` + `memgov-guard` + target learned rules → HiGHS MILP → offline Adaptive ML + optional LLM). Live web UI with dynamic Adaptive ML / MILP / rules / plain QNX control lanes, one-click fault injection, 10 self-checking scenarios, record/replay/report/verify, `forecast-bench`, PLMS export (`FREEMEM` + `DATA`), one-command QEMU demo (`scripts\demo.ps1`) and POSIX `Makefile`. |
| Potential Impact | Digital cockpit A/B: **1,774 → 0** allocation failures on VM (**1,733 → 0** and **0 late frames** on bare-metal Ryzen 5 3500U, **1,711 → 0** on QNX Arm64), 33.0 → 0 s at CRITICAL, 44 µs median reaction, 0.114% CPU, 3.0 MiB RAM. Minimum RAM capacity sweep: **768 → 512 MiB (33.3% less RAM)** for identical 750-request checksums across 26 runs. Budget-aware OTA verification: **6.98x less private RAM** (4/4 pairs, identical CRC). Target-side learned rules: **118.5 s → 0 s** at LOW pressure across 10 bare-metal burst iterations, surviving PC disconnect. |
| Innovation & AI Creativity | Two genuinely measured, offline-capable adaptive learning mechanisms on top of deterministic QNX enforcement: (1) **Adaptive ML (`advisor-ml`)** — strictly causal 4-expert Hedge ensemble + per-program signatures + system-wide free-RAM drawdown tracker reducing 30 s `min_free` forecast MAE by **5.7%** (334 VM windows) and **9.0%** (461 bare-metal windows, **42.1%** on `/dev/shmem` drains), checked by HiGHS MILP; (2) **Shadow-verified target rule learning** (`memgov-agent` + `memgov-supervisor`) mining recurring incidents into bounded rules verified in shadow on-target before activation (eliminating 100% of LOW pressure while surviving network loss); plus an optional schema-validated LLM advisor gated behind the same verification pipeline. |

## Requirements checklist (Official Rules §4)

| Requirement | Status |
|---|---|
| Public GitHub repository with all source, assets and instructions | `kay30kim/QNX-AI-Adaptive-Memory-Manager` (public; boot image recipe in `image/`, BSP excluded per QNX license) |
| Open-source license detectable in repository | `LICENSE` (MIT) |
| Genuinely builds for and runs on QNX 8.0 | `scripts/build-qnx.ps1` + root `Makefile` (`qcc` SDP 8.0, `x86_64` and `aarch64le`), 55/55 live bare-metal checks, recorded bare-metal + QEMU + Arm64 evidence |
| Build and run instructions with QNX version, target and toolchain | README "Quick start" and "Build and run" (Windows PowerShell + Linux/macOS `Makefile`) |
| Text description of features | Ready below |
| Demo video < 3 min, public on YouTube, running on the device | Script in [demo-script.md](demo-script.md). **To do:** record and upload |
| Evidence of QNX use, with files and functions named | README "How it uses QNX" + list below |
| English | All repository text and dashboards are in English |

## Devpost text description (copy-paste ready)

### Inspiration

On QNX OS 8.0, all memory is wired at allocation time (`MAP_LAZY` is ignored) and there is no OOM killer. Inside a mixed-criticality digital cockpit, robot, or medical device where critical and best-effort processes share one QNX instance, a single leaking infotainment app or oversized OTA buffer causes the very next allocation anywhere — including the 60 fps instrument cluster — to fail with `ENOMEM`.

### What it does

**memgov** is a fault-tolerant, four-layer adaptive memory governance system for QNX 8.0 where every layer stays safe if everything above it hangs, crashes, or loses the network:

1. **Kernel enforcement (`procnto`)**: `RLIMIT_FREEMEM` class tiers and `RLIMIT_DATA` caps/budgets enforced at allocation time with zero polling overhead.
2. **Target resource manager (`memgov` + `memgov-guard` + `memgov-agent`)**: Registers `/dev/memgov`, discovers processes via `procmgr` events, reacts to kernel memory triggers in **44 µs (p50)**, freezes leakers without killing them, coordinates cooperative admission grants with **kernel-verified reclaim** (`credit = min(acknowledged, observed private-memory drop)`), journals exact original limits in `/dev/shmem` (CRC32, two alternating slots, `(PID, program, start_ns)` identity), and runs **shadow-verified learned rules** autonomously even if the host disconnects.
3. **Host MILP optimizer (`memgov-studio` + HiGHS)**: Every 5 s over a fenced/expiring control lease, solves a time-indexed multiple-choice knapsack MILP (warm-started and dominance-checked against exact 1 s simulation) to assign per-process RAM budgets and class tiers for the next 30 s.
4. **Offline Adaptive ML & optional LLM gate**: Built-in `advisor-ml` runs a strictly causal 4-expert Hedge ensemble + per-program behavior signatures + system-wide free-RAM drawdown tracker (zero API keys), while `memgov-supervisor` mines recurring incidents into bounded rules verified through grammar → static safety → replay → target-side shadow firing → promotion. An optional OpenAI adapter plugs into the same guarded verification gate and can never apply a worse or unsafe plan.

### Measured results (all reproducible from committed recordings)

- **Digital cockpit A/B (VM, QEMU, bare-metal AMD Ryzen 5 3500U, QNX Arm64 QEMU):** Cluster frames lost to failed allocations dropped **1,774 → 0** (VM), **1,733 → 0 with 0 late frames** (bare-metal laptop), and **1,711 → 0** (QNX 8.0 `aarch64le` in QEMU); CRITICAL time **33.0 s → 0 s**; overhead **0.114% CPU** and **3.0 MiB RAM**.
- **Less RAM for the same work:** In a 26-run capacity sweep with identical 750-request checksums, memgov grants + verified reclaim lowered minimum guest RAM from **768 MiB (fixed budgets) to 512 MiB (33.3% less)**. A budget-aware OTA verifier (`DCMD_MEMGOV_POLICY`) verified the same 8 MiB image with **6.98× less private RAM** (4/4 paired rounds, identical CRC).
- **Measurable offline ML & target learning:**
  - `memgov-studio forecast-bench` (strictly causal replay across **795** recorded 30 s QNX windows): Adaptive ML reduces `min_free` forecast MAE by **5.7%** on VM runs and **9.0%** on bare metal (**-33.5% to -42.1%** on unmodeled `/dev/shmem` drains) while cutting optimistic bias by **24–29%**.
  - On bare metal (`docs/experiments.md`), `memgov-agent` + `memgov-supervisor` automatically learned a precursor rule in 2 burst iterations, verified it in shadow, and eliminated LOW pressure (**118.5 s → 0 s** across 10 iterations), continuing autonomously after killing the PC supervisor.
- **Fault-tolerance verification:** **55/55** live QNX integration checks on bare metal (`qnx-amd.local`), **48/48** on QNX 8.0 `aarch64le` in QEMU, **10/10** self-checking battery scenarios, **91** Rust unit tests (HiGHS and `microlp`), and **151** Python tests.

### How it uses QNX-specific technologies

- **`src/memgov/memgov.c`**: `resmgr_attach("/dev/memgov")`, custom `io_read`, `io_devctl`, `io_unblock` (`MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(EINTR)`), `MsgVerifyEvent`, deferred `_RESMGR_NOREPLY` / `MsgReply` / `MsgReplyv`, `procmgr_value_notify_add(FREE_MEM | PRIVATE_MEM)`, `procmgr_event_notify_add(PROCESS_CREATE | DEATH | CONTIG_ALLOC_FAIL)`, `prlimit(RLIMIT_FREEMEM | RLIMIT_DATA)`, `MsgDeliverEvent`, `timer_create`, `SCHED_RR`.
- **`src/memgov/memgov_guard.c` & `memgov_proc.h`**: `TimerTimeout(_NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY)`, `posix_spawn`, `DCMD_PROC_INFO` start-time identity verification, `/dev/shmem` dual-slot CRC32 journal.
- **`src/libmemgov/libmemgov.h`**: Header-only QNX client SDK (`memgov_connect`, `memgov_wait`, `memgov_my_policy`, `memgov_request`, `memgov_set_reclaimable`, `memgov_reclaim_info`, `memgov_reclaim_ack`) with zero-overhead no-op fallback when memgov is absent.
- **`src/agent/memgov_agent.c` & `memgov_identify.c`**: `DCMD_PROC_MAPINFO` `/dev/shmem` orphan detection, `pci_device_find()` + CPUID platform classification, Unix-socket agent protocol (`mgp/1`).
- **`image/` & `image/qemu-aarch64/`**: Custom QNX 8.0 UEFI x86_64 boot image built from QNX's stock BSP (`mkifs`, `mkfatfsimg`, `mkqnx6fsimg`, `diskimage`) and `aarch64le` QEMU image (`mkqnximage`), plus root `Makefile` and `scripts/build-qnx.ps1` (`qcc` SDP 8.0).
