# Devpost submission notes

Deadline: **December 15, 2026, 2:00 pm Eastern Time** (Official Rules §1).

[Test inventory and timings](test-inventory.md) · [Track the remaining submission tasks](engineering-plan.md#hackathon-checklist) ? [Review the drive recordings](sessions/sdv/) ? [Check the cockpit stress test](sessions/baremetal-amd/cockpit-report.md)

## Category

The form takes exactly one category. A project can also win one bonus prize and the Community Choice prize.

| Category | Fit | Notes |
|---|---|---|
| **Automotive & Mobility** (recommended) | MANGO is a runtime memory governor for software-defined vehicle (SDV) cockpits, validated on a 6-subsystem delivery-van cockpit on bare-metal QNX 8.0 | Strongest "Potential Impact" case: completes the simulated drive with a 512 MiB smaller memory budget while protecting safety-critical functions |
| Developer Tooling & Host Tools | MANGO studio (record, replay, report, verify, HiGHS MILP optimizer, `sdv-report`, `forecast-bench`, PLMS export) and `mangoctl` | Also strong, but the core innovation is a real-time QNX runtime service |
| Low-level Software | Not eligible: requires Driver Development Kit (DDK), and MANGO deliberately uses no DDK | |

**Bonus target: Best Use of QNX-specific Technologies.** Official rules highlight "native message passing, resource managers, microkernel architecture, … real-time services, and security policies" — MANGO is built directly from all of them: a fixed-priority (`_NTO_CHF_FIXED_PRIORITY`) resource manager (`/dev/memgov`), least-privilege kernel lockdown via `procmgr_ability()`, `procmgr_value_notify_add`, `procmgr_event_notify_add`, `prlimit(RLIMIT_FREEMEM | RLIMIT_DATA)`, verified reclaim via `MsgDeliverEvent` / deferred `_RESMGR_NOREPLY` / `MsgReply`, `DCMD_PROC_MAPINFO` `/dev/shmem` orphan detection, custom QNX 8.0 UEFI boot image (`image/`), and 64-bit Arm (`aarch64le`).

## Judging criteria (equally weighted) and evidence

| Criterion | Evidence |
|---|---|
| Technological Implementation | Hardened QNX 8.0 resource manager (`/dev/memgov`, API v5) on a `_NTO_CHF_FIXED_PRIORITY` dispatch channel (disabling client priority inheritance so low-priority callers cannot drop `memgov` below priority 21) with 15 unused root abilities denied & locked via `procmgr_ability()`, explicit safe subscriber pulse priorities in `libmemgov.h`, `io_read`/`io_devctl`/`io_unblock` (`MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(EINTR)`), `MsgVerifyEvent`, per-OCB `REPORT` throttling, `procmgr_value_notify_add` (4 µs triggers), `procmgr_event_notify_add`, `prlimit(RLIMIT_FREEMEM | RLIMIT_DATA)`, held `_RESMGR_NOREPLY` admission grants with negative-headroom `mg_reclaim_need()`, dedicated critical wait slots, verified reclaim (`credit = min(ack, Δprivate)`), `MG_OK` recovery dwell + `SIGKILL` escalation, dual-slot CRC32 `/dev/shmem` journal, `mango-guard` (`TimerTimeout` + pre-`open()` watchdog), `mango-agent` (`DCMD_PROC_MAPINFO` orphan detection + fenced `DCMD_MEMGOV_LEASE2`), `mango-supervisor` (portable C11, `CLOCK_MONOTONIC`), `mango-identify` (CPUID + `pci_device_find`), HiGHS MILP solver in the C++17 studio, custom BSP UEFI image (`image/`), cross-platform `Makefile`; C and C++ only. **65/65** live checks on bare-metal AMD Ryzen 5 3500U, **48/48** with the earlier suite on VM/QEMU/Arm64 (`aarch64le`), **10/10** battery scenarios, **72** C++ Studio tests, 10 host C/C++ suites. |
| Design | One unified 4-layer fault-tolerant architecture (`procnto` → fixed-priority `/dev/memgov` + `mango-guard` + target persisted learned rules → Optimizer [HiGHS MILP / online planner] → offline Adaptive ML & configurable AI verification gate with `disabled`, `failure_triggered`, `event_driven`, `unrestricted` modes). Every layer stays safe if everything above it crashes or disconnects. Real industrial libraries on QNX 8.0 (`liblzma -9` log uploader + OpenSSL 3 SHA-256/Ed25519 + `zlib` OTA client), one-command QEMU demo (`scripts\demo.ps1`), POSIX `Makefile`, and live Studio UI. |
| Potential Impact | **Delivery-van SDV cockpit (bare-metal QNX 8.0, 4,114 MiB emulated SoC domain):** reactive `memgov` cuts mean physical RAM by **360 MiB** vs static partitions (5,885 vs 6,245 MiB, **86.4%** route tile hits, 5/6 uploads); with the target-side learned rule, `memgov` saves **264 MiB (8.15% of mean domain usage, 4.22% of whole-machine usage)** while tripling route re-plan cache hits (**29.9% → 89.3%**, **6.5× less decode CPU**), keeping 6/6 simulated rear-view deadlines (`≤ 133 ms` vs 2.0 s limit) and **6/6** uploads (**0 refused allocations**). **512 MiB smaller carved-out domain (3,602 MiB, CRC-32 OTA):** MANGO completes the exact same work at **55.7%** cache hits where static partitions collapse to **2.7%**. **Held-out unseen route (Seed 99, upgraded OpenSSL 3 Ed25519 + zlib OTA) & mid-run controller kill (`SIGKILL` of `mango-supervisor` + `mango-agent` at `t = 200 s`):** frozen Seed-7 rule cuts refused allocations **31 → 0**, pressure episodes **4 → 0**, panic trims **7,054 → 0 MiB**, uploads **4/6 → 6/6**, and survives losing the supervisor and agent mid-drive. **Cockpit A/B:** **1,733 → 0** cluster frames lost on bare metal (**1,711 → 0** on Arm64). **Capacity sweep:** **768 → 512 MiB (−33.3%)**. Overhead: **0.10–0.11% CPU**, **3.5 MiB RAM**, **44 µs** reaction. |
| Innovation & AI Creativity | **Verified AI & Target Rule Learning behind a deterministic safety gate** — never trusting an LLM to beat a MILP solver at arithmetic or touch QNX directly. Four configurable AI operating modes (`disabled`, `failure_triggered`, `event_driven`, `unrestricted`, tested end-to-end) pair with `mango-supervisor`'s demand-profile rule miner. An offline causal Hedge forecaster, kept out of the controller (`forecast-bench`: `-5.7%` VM / `-9.0%` bare-metal 30 s `min_free` MAE, `-42.1%` on `/dev/shmem` drains), measures how far the solver's linear forecast is off. Every candidate rule passes grammar → static safety (blocking protected system services like `io-usb-otg`) → incident replay → on-target shadow firing → active promotion, and keeps protecting the vehicle offline after disconnecting from the host. |

## Requirements checklist (Official Rules §4)

| Requirement | Status |
|---|---|
| Public GitHub repository with all source, assets and instructions | `kay30kim/QNX-AI-Adaptive-Memory-Manager` (public; boot image recipe in `image/`, BSP excluded per QNX license) |
| Open-source license detectable in repository | `LICENSE` (MIT) |
| Genuinely builds for and runs on QNX 8.0 | `scripts/build-qnx.ps1` + root `Makefile` (`qcc` SDP 8.0, `x86_64` and `aarch64le`, `-Werror`), **83/83** live bare-metal integration checks, bare-metal + QEMU + Arm64 evidence |
| Build and run instructions with QNX version, target and toolchain | README "Quick start" and "Build and run" (Windows PowerShell + Linux/macOS `Makefile`) |
| Text description of features | Ready below |
| Demo video < 3 min, public on YouTube, running on the device | Rendered 2:43 (163 s) visual-first Motion Canvas 1080p30 master in Polestar matte HMI style (`videopresentacion/out/memgov-mc-1080p30.mp4`, captions `memgov-mc.srt`, script in [demo-script.md](demo-script.md)) with hero-to-PiP presenter placeholder + `overlay_mc_presenter.ps1`. **Final step for owner:** overlay presenter clip & upload to YouTube Public |
| Evidence of QNX use, with files and functions named | README "How it uses QNX" + list below |
| English | All repository text, UI, and video are in English |

## Devpost text description (copy-paste ready)

### Inspiration

On QNX OS 8.0, all memory is wired at allocation time (`MAP_LAZY` is ignored) and there is no OOM killer. In a consolidated software-defined vehicle (SDV) cockpit where safety-critical subsystems (instrument cluster, surround-view camera) share a single 4 GiB DRAM pool with elastic caches, an on-device voice assistant, an OpenSSL-verified OTA updater, and third-party telematics uploaders, conventional static partitions waste hundreds of megabytes of expensive LPDDR4 while uncoordinated growth causes sudden `ENOMEM` failures and lost work.

### What it does

**MANGO** is a fault-tolerant, four-layer adaptive memory governance middleware for QNX 8.0 where every layer stays safe if everything above it hangs, crashes, or loses connectivity:

1. **Kernel enforcement (`procnto`)**: `RLIMIT_FREEMEM` class tiers and `RLIMIT_DATA` caps/budgets enforced directly in the kernel's allocation path with zero polling overhead.
2. **Hardened target resource manager (`/dev/memgov` + `mango-guard` + `mango-agent`)**: Runs on a `_NTO_CHF_FIXED_PRIORITY` dispatch channel with 15 unused root abilities denied and locked via QNX's `procmgr_ability()`. Reacts to 4 µs kernel free-memory triggers (`procmgr_value_notify_add`), coordinates admission grants with **kernel-verified reclaim** (`credit = min(acknowledged, observed private-memory drop)`), reserves dedicated wait slots for critical processes, journals original limits in `/dev/shmem` (dual-slot CRC32, `(PID, program, start_ns)` identity), and executes **shadow-verified learned rules** autonomously on the target even if the host disconnects.
3. **Optimizer (`mango-host` HiGHS MILP + `mango-supervisor` online planner)**: Assigns dynamic per-process RAM budgets, tiers, and proactive reclaims over expiring control leases (Studio) and fenced epoch+nonce `DCMD_MEMGOV_LEASE2` leases (agent/supervisor), automatically reverting remote overrides on lease expiry.
4. **Offline forecaster & Configurable AI Verification Gate**: an offline causal 4-expert Hedge ensemble + drawdown tracker (`forecast-bench`, not in the controller) and `mango-supervisor` (demand-profile rule miner + configurable `ai.mode = disabled | failure_triggered | event_driven | unrestricted`). Optional external AI proposes semantic diagnoses and bounded rules that pass through the identical deterministic grammar → static-safety → replay → on-target shadow verification pipeline before activation.

### Measured results (see linked reports for platforms and workloads)

- **Delivery-van SDV cockpit (bare-metal AMD Ryzen 5 3500U, QNX 8.0, 4,114 MiB carved-out domain):**
  - **Reactive `memgov` alone:** **−360 MiB less mean physical RAM** than static partitions (5,885 vs 6,245 MiB), **6/6** FMVSS 111 reversing deadlines (`≤ 119 ms`), route cache hits **29.9% → 86.4%** (**5.1× less decode CPU**), 5/6 uploads (22 refused).
  - **`memgov` + target learned rule:** **264 MiB less RAM than static partitions** (8.15% of mean domain usage, 4.22% of whole-machine usage), **6/6** FMVSS 111 reversing deadlines (`≤ 133 ms`), route cache hits **29.9% → 89.3%** (**6.5× less decode CPU**), **6/6** uploads with **0 refused allocations**.
  - **512 MiB smaller carved-out domain (3,602 MiB, CRC-32 OTA):** completes the exact same checksum-verified work at **55.7%** cache hits where static partitions collapse to **2.7%**.
  - **Held-out unseen route (Seed 99, upgraded real OpenSSL 3 SHA-256/Ed25519 + `zlib` OTA & `liblzma -9`) & mid-run controller kill (`SIGKILL mango-supervisor mango-agent` at `t = 200 s`):** the frozen rule trained on Seed 7 cuts `fleet-sync` refused allocations **31 → 0**, pressure episodes **4 → 0 (`0.000 s`)**, panic cache trims **7,054 → 0 MiB**, and lifts uploads **4/6 → 6/6** — and keeps delivering **6/6 uploads and 0 pressure episodes** even after killing the supervisor and agent mid-drive.
- **Digital cockpit A/B & capacity sweep:** Cluster allocation failures **1,733 → 0** on bare metal (**1,711 → 0** on QNX 8.0 `aarch64le`); minimum guest RAM **768 → 512 MiB (−33.3%)**; budget-aware OTA **6.98× less private RAM**.
- **Overhead & verification:** **0.10–0.11% of 1 CPU core**, **3.5 MiB private RAM**, **44 µs** median kernel reaction; **83/83** live bare-metal QNX integration checks (48/48 with the earlier suite on QNX 8.0 `aarch64le`), **10/10** battery scenarios, **67** C++ Host and Studio tests, and 10 host C/C++ suites (including the 4 AI modes end to end); the archived OpenAI campaigns replay exactly with `mango-host verify-evidence`.

### How it uses QNX-specific technologies

- **`src/memgov/memgov.c`**: `ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT)`, `procmgr_ability()` least-privilege lockdown (15 root abilities denied & locked), `resmgr_attach("/dev/memgov")`, custom `io_read`/`io_devctl`/`io_unblock` (`MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(EINTR)`), `MsgVerifyEvent`, deferred `_RESMGR_NOREPLY` / `MsgReply` / `MsgReplyv`, `procmgr_value_notify_add(FREE_MEM | PRIVATE_MEM)`, `procmgr_event_notify_add(PROCESS_CREATE | DEATH | CONTIG_ALLOC_FAIL)`, `prlimit(RLIMIT_FREEMEM | RLIMIT_DATA)`, `MsgDeliverEvent`, `timer_create`, `SCHED_RR`.
- **`src/memgov/memgov_guard.c` & `memgov_proc.h`**: `TimerTimeout(_NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY)` with pre-`open()` hang detection, `posix_spawn`, `DCMD_PROC_INFO` start-time identity verification, `/dev/shmem` dual-slot CRC32 journal.
- **`src/libmemgov/libmemgov.h`**: Header-only QNX client SDK with explicit bounded pulse priorities (eliminating subscriber priority inversion), `O_CLOEXEC`, and zero-overhead no-op fallback when MANGO is absent.
- **`src/agent/memgov_agent.c` & `memgov_identify.c`**: `DCMD_PROC_MAPINFO` `/dev/shmem` orphan detection, `pci_device_find()` + CPUID platform classification, fenced `DCMD_MEMGOV_LEASE2`, Unix-socket agent protocol (`mgp/1`).
- **`src/sdv/fleet_sync.c` & `src/sdv/ota_agent.c`**: Real QNX 8.0 system libraries (`liblzma.so.5`, `libcrypto.so.3` OpenSSL 3 SHA-256 + Ed25519, `libz.so.2`).
- **`image/` & `image/qemu-aarch64/`**: Custom QNX 8.0 UEFI x86_64 boot image (`mkifs`, `mkfatfsimg`, `mkqnx6fsimg`, `diskimage`) and `aarch64le` QEMU image (`mkqnximage`), plus root `Makefile` and `scripts/build-qnx.ps1` (`qcc` SDP 8.0).
