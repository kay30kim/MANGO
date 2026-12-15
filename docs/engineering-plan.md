# Engineering Plan: QNX 8.0 Hardening & C/C++ Consolidation

Single authoritative engineering plan for `memgov` (replaces the completed 2026-12-10 checklist). Designed so any developer or coding agent can execute phases in order while keeping the repository buildable, verified, and demo-ready after every phase.

- **Target:** QNX Global Hackathon 2026 (deadline **2026-12-15 14:00 ET**). Category: **Automotive & Mobility** + **Best Use of QNX-specific Technologies**.
- **Branch & hygiene rules:** Work on `nico/memory`; do not push unless asked; one commit per phase; never commit `image/artifacts/`, `image/bsp/`, `image/qemu-aarch64/{pkgs,vm,logs}/`, `.build/`, or local absolute paths; never flash USB or reboot `qnx-amd.local`; keep `-Wall -Wextra -Werror -Wno-format-truncation` on all C/C++ targets.
- **Core invariant:** Protection must hold with **zero AI, zero network, and zero host tools**. Every published claim must be measured and reproducible on QNX OS 8.0.

---

## Hackathon checklist

Updated December 13, 2026. Use this list for the submission and [section 6](#6-execution-checklist) for engineering work. The [submission notes](submission.md) list December 15 at 14:00 ET as the deadline.

### Before submitting

- [x] Link the headline results to individual reports and explain how to subtract the simulated RAM reservation.
- [x] Run `scripts\build-host.ps1` on Windows. All 72 Studio tests and 10 host suites passed.
- [x] Reprocess all 17 archived drives using `sdv-report --no-write`, including the seed 99 controller failure.
- [ ] Finish the [demo video](demo-script.md). Replace the presenter placeholder, show the running QNX target, include the 200 s disconnect and check the final cut stays under three minutes.
- [ ] Publish the video publicly, verify playback and captions while signed out, then add the link to the README and Devpost.
- [ ] Test the public repository from a fresh checkout. Follow the README, check the image prerequisites and save the QEMU demo report. Confirm the repository, license and evidence links open while signed out.
- [ ] Check the final Devpost text against the reports. Keep the cockpit stress test separate from the delivery route. Label the 512 MiB reduction as a simulated budget change. Select Automotive & Mobility, submit and save the confirmation.

### If time allows

- [ ] Rerun the live integration suite on the final revision and archive the output with the commit ID. Keep the earlier Arm64 result labelled as 48 checks.
- [ ] Record a continuous fallback clip of the live demo in case the presentation machine cannot boot the guest.

## 1. Completed Baseline (Already Done — Do Not Re-Implement)

Previous phases (0–7) are complete and verified (`57/57` bare-metal checks on `qnx-amd.local`, `21/21` x86_64 & aarch64le `-Werror`, `7/7` host C/C++ test suites):

- Core QNX resource manager (`/dev/memgov`), `procmgr_value_notify_add`, `PROCMGR_EVENT_CONTIG_ALLOC_FAIL` subscription ([memgov.c](../src/memgov/memgov.c)), `iofuncs.unblock` (`MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(EINTR)`), `MsgVerifyEvent`, `_NTO_CHF_FIXED_PRIORITY`.
- Admission grants (`DCMD_MEMGOV_REQUEST`) with **pending reservation accounting already implemented** (`mg_headroom(st.free, grant_reserve(), grants_outstanding())` in [memgov.c](../src/memgov/memgov.c)) and PID-reuse validation (`start_ns` + program name in [memgov_proc.h](../src/memgov/memgov_proc.h)).
- Fenced `LEASE2` (`epoch` + `nonce`), shadow-verified rule learning (`memgov-agent` + `memgov-supervisor` in portable C11), OpenSSL 3 + `zlib` `ota-agent`, real `liblzma -9` `fleet-sync`, SDV cockpit experiment (`static` vs `uncoordinated` vs `memgov`).

---

## 2. QNX OS 8.0 Bare-Metal Verified Facts & Guardrails

Every item below was experimentally verified on bare metal (`QNX qnx-amd 8.0.0 x86_64`, Ryzen 5 3500U, 7,122 MiB RAM) and checked against QNX SDP 8.0 headers. Respect these constraints before editing code:

| Mechanism | Verified QNX OS 8.0 Behavior | Engineering Implication |
|---|---|---|
| `PROCMGR_VALUE_PRIVATE_MEM` vs `RLIMIT_DATA` | `PRIVATE_MEM` == `as_stats.map_private` (includes `.bss` + **all thread stacks**). `procnto` enforces `RLIMIT_DATA` against `as_stats.rlimit_data` (excludes `.bss` + stacks). Test with 8 MiB `.bss` + 8×512 KiB stacks (`priv=13.2 MiB`, `rlimit_data=12 KiB`): `RLIMIT_DATA = priv + 1 MiB` **allowed an 8 MiB leak after freeze**. | Compute `RLIMIT_DATA` freeze caps and cooperative budget headroom from `as_stats.rlimit_data` (read on cold paths only; 45.3 µs/call). |
| `/proc/<pid>/vmstat` format | Keys are `as_stats.<name>=0x...` in **pages** (×4096). Unprefixed `map_shared=` always returns `-1`. | Fix `memgov_agent.c` parser to match `as_stats.map_shared=` × `pagesize`. |
| `RLIMIT_AS` on `MAP_SHARED` & `MAP_STACK` | Setting `RLIMIT_AS` above or even **below** current `as_stats.map_size` keeps existing SHM writable and **blocks new `mmap(MAP_SHARED)` (`SHM_ANON` & named) and `mmap(MAP_STACK)` with `ENOMEM`**. Note: `ftruncate()` on an unmapped SHM fd wires RAM without growing `map_size`. | Use per-PID `RLIMIT_AS` on freeze/SHM/stack leaks; keep `RLIMIT_FREEMEM` + `RLIMIT_NOFILE` as backstop for unmapped-fd `ftruncate` leaks. |
| `DCMD_PROC_MAPINFO` on `SHM_ANON` | Exposes anonymous SHM (`MAP_SHARED`, `dev`, `ino`, `size`) at 19.1 µs/proc (~1.8 ms system-wide). | Group `MAP_SHARED` by `(dev, ino)` on incidents/probes for exact `SHM_ANON` attribution + deduplicated SHM + PSS. |
| `procmgr_ability()` non-root drop | 8-ability `PROCMGR_ADN_NONROOT \| PROCMGR_AOP_ALLOW \| PROCMGR_AOP_LOCK` allowlist (`RLIMIT_PEER`, `RLIMIT`, `SIGNAL`, `PATHSPACE`, `XPROCESS_QUERY`, `EVENT`, `PRIORITY`, `PUBLIC_CHANNEL`) + `DENY \| LOCK \| EOL` + `setgid`/`setuid` works 100% on root targets while blocking `fork()` (`EPERM`). | Replace `memgov`'s `uid=0` 15-item denylist with true non-root allowlist drop. |
| QNX 8.0 `malloc` / `mallopt` / `mallinfo` | `MALLOC_ARENA_CACHE_*` (QNX 7.1) is **deprecated** and returns `0`. Active options: `M_TRIM_THRESHOLD` (returns `1`), `M_MMAP_THRESHOLD` (256 KiB), `M_GRANULARITY`. Freeing 16,383/16,384 × 1 KiB blocks retains **100% (17.17 MiB, `fordblks=17.05 MiB`)** when 1 tail block pins the arena. | Never use `MALLOC_ARENA_CACHE_*`. Wire `mallinfo()` into `libmemgov.h` so `memgov-agent` diagnoses pinned-tail fragmentation live. |
| `POSIX_MADV_DISCARD_NP` & `MAP_LAZY` | `POSIX_MADV_DISCARD_NP` returns `0` with `priv_drop=0, free_gain=0` (all QNX 8.0 memory is wired). | Cooperative reclaim must continue using `munmap()`. |
| `SHMCTL_REVOCABLE` + `shm_revoke()` | Works (`shm_ctl=0, shm_revoke=0`), dissociates mappings (`SIGSEGV` on access), `ftruncate(0)` returns `EINVAL`, RAM freed only on `close(fd)`. | **Do not** use on arbitrary apps; document as future opt-in broker research only. |
| APS & Resource Constraint Thresholds (RCT) | APS is removed in QNX 8.0. `sysconf(_SC_RCT_MEM)` returns `-1` on target; `sys/procmgr.h` defines `PROCMGR_AID_RCONSTRAINT` while QNX 8.0 Security Guide marks it *Not used*. | Do not rely on APS or RCT as active guarantees; document the verified RCT discrepancy in `docs/research.md`. |
| `/dev/shmem` semantics | `/tmp` is `/dev/shmem` (non-executable); `/dev/shmem` does **not** support `rename()`. | Deploy target test binaries under `/data/home/root/`; avoid `rename()` in `/dev/shmem` (use `pwrite` + `ftruncate` or double-slot journal). |
| `/proc/vm/stats` snapshot reads | Single-read snapshot; truncates silently if read buffer is too small. | Read with a 16 KiB buffer and detect truncation (`n == sizeof(buf) - 1`). |
| Syscall latency baseline (bare metal) | `procmgr_value_current=5.82 µs`, `DCMD_PROC_MAPINFO=19.10 µs`, `save_state(open+pwrite4K+close)=15.84 µs`, `proc_vmstat=45.29 µs`, `refresh_identity(ctl+exefile)=47.07 µs`. | Batch `save_state()`, keep journal fd open, avoid unnecessary `refresh_identity()` on hot paths. |

---

## 3. Language Consolidation Target: 7 Languages → C11 + C++17

The repository currently mixes **7 languages across 150+ code files (~32,500 LOC)**:

| Language | Current Files / LOC | Action | Target State |
|---|---:|---|---|
| **C (`.c`, `.h`)** | 36 / 13,668 | Keep & harden (Phases 1–3) + port image auditor | **Primary language** (all QNX target binaries + core host tools) |
| **C++ (`.cpp`, `.hpp`)** | 9 / 1,334 | Expand to replace Rust `memgov-studio` with native HiGHS C++ API (Phase 5); optionally port `src/workloads/` to C11 if pure-C QNX target is desired | **Host Studio + HiGHS MILP** (~3,800 LOC, 8 files; shares `src/common/`) |
| **Rust (`.rs`, `.toml`)** | 21 / 7,405 | **Port to C++17 & remove (Phase 5).** `Cargo.toml` only depends on `serde_json` and `good_lp` (which compiles **C++ HiGHS** via CMake + `libclang`!). Delete `shadow_main.rs` (Python bridge) and `manual_advisor.rs` (~2,100 LOC eliminated outright). | **0 files** (eliminates `rustc`, `cargo`, `libclang`, `bindgen`) |
| **Python (`.py`)** | 42 / 6,794 | **Retire legacy AI campaign & port utilities (Phase 4).** ~80% is Sprint 4–6 OpenAI campaign code superseded by C11 `memgov-supervisor` (which already calls OpenAI via `curl`). Port `audit_elf.py`/`validate_image.py` → `src/tools/memgov_img_audit.c` (C11). Preserve committed `docs/evidence/` data. | **0 files** (eliminates Python runtime dependency) |
| **PowerShell (`.ps1`)** | 43 / 2,642 | **Delete 22 legacy advisor/manual wrappers; consolidate remaining 21 → ~6 thin scripts** (`build-qnx`, `build-host`, `deploy`, `test-memgov`, `run-experiments`, `qemu-target` + image build/flash). Keep `Makefile` for POSIX. | **~6 thin OS scripts** (~900 LOC) |
| **POSIX Shell (`.sh`)** | 4 / 150 | **Keep as-is** (`scripts/target/*.sh`, `image/scripts/validate_target.sh`, `image/qemu-aarch64/build.sh`). | **4 tiny target scripts** (150 LOC) |
| **HTML/JS (`.html`)** | 2 / 1,011 | Keep `web/index.html` (884 LOC) embedded inside C++ `memgov-studio`; delete obsolete `benchmark_dashboard.html`. | **1 embedded UI file** (884 LOC, zero Node.js) |

> **Execution order:** Phases 1–3 (QNX fixes in C11) come first because they change what the target does; Phases 4–5 (languages) only change the host side and were done in parallel once the 65-check suite passed. Phase 6 closes. The repo stays shippable after every phase.

**State after Phases 4–5 (2026-12-13, files on disk outside `docs/`):**

| Language | Files / LOC | Where |
|---|---:|---|
| C (`.c`, `.h`) | 38 / 15,276 | QNX target programs, `memgov-supervisor`, host tools and their tests |
| C++ (`.cpp`, `.hpp`) | 44 / 13,128 | `memgov-studio` (HiGHS fetched by CMake), `memory_workload` and its tests |
| PowerShell (`.ps1`) | 25 / 2,651 | Windows build, deploy, test and image scripts |
| POSIX shell (`.sh`) | 5 / 193 | target-side scripts |
| HTML (`.html`) | 1 / 904 | the studio UI, embedded at build time |
| Rust, Python | 0 | retired; one inline Win32 disk-write helper in `image/scripts/flash_usb.ps1` still runs `python` |

---

## 4. Phased Implementation Plan

### Phase 1: QNX 8.0 Accounting, Shared-Memory Attribution & `RLIMIT_AS` Containment (P0 — Pure C11)

#### 1.1 Fix `RLIMIT_DATA` vs. `PROCMGR_VALUE_PRIVATE_MEM` Accounting Mismatch
- **Files:** [src/memgov/memgov_proc.h](../src/memgov/memgov_proc.h), [src/memgov/memgov_policy.h](../src/memgov/memgov_policy.h), [src/memgov/memgov_api.h](../src/memgov/memgov_api.h), [src/memgov/memgov.c](../src/memgov/memgov.c), [src/memgov/memgovctl.c](../src/memgov/memgovctl.c), [src/demo/ota_verify.c](../src/demo/ota_verify.c), [src/sdv/ota_agent.c](../src/sdv/ota_agent.c), [src/demo/tile_service.c](../src/demo/tile_service.c), [src/workloads/memgov_cache.h](../src/workloads/memgov_cache.h), [tests/memgov_policy_test.c](../tests/memgov_policy_test.c)
- **Changes:**
  1. Add `mg_read_vmstat_bytes(pid_t pid, const char *field, uint64_t *out)` in `memgov_proc.h` matching `as_stats.<field>=` and multiplying by `sysconf(_SC_PAGESIZE)`.
  2. Query `as_stats.rlimit_data` **only on cold paths** (computing a `FREEZE` cap, answering `DCMD_MEMGOV_POLICY` when capped, and applying `SET_PROC` budgets) — never on the 2 Hz tick.
  3. Add `rlimit_data_bytes` alongside `private_bytes` in `mg_policy_t` and `mg_proc`. Compute `mg_freeze_value()` from `rlimit_data_bytes + margin` (falling back to `priv` only on read failure).
  4. Update cooperative clients to compute `RLIMIT_DATA` headroom as `cap_bytes - rlimit_data_bytes` (fallback `private_bytes` if `0`).
  5. Audit `RLIMIT_FREEMEM` per-mille rounding against managed `page_count * page_size` in `memgov_policy.h`.
- **Verification:** Unit test in `memgov_policy_test.c` + bare-metal probe (8 MiB `.bss` + 8×512 KiB threads frozen → subsequent 2 MiB `mmap(MAP_PRIVATE|MAP_ANON)` returns `ENOMEM`).

#### 1.2 Fix `memgov-agent` Shared-Memory Parser, `/proc/vm/stats` Buffer & `SHM_ANON`/PSS Attribution
- **Files:** [src/agent/memgov_agent.c](../src/agent/memgov_agent.c), [src/memgov/memgov.c](../src/memgov/memgov.c), [tests/memgov_agent_test.c](../tests/memgov_agent_test.c)
- **Changes:**
  1. Fix `vmstat_field()` in `memgov_agent.c` to match `as_stats.<key>=` and multiply by `pagesize`. Replace hardcoded `p->map_shared = -1` in `incident_close()` with real `vmstat_field(pid, "map_shared")` (and cache peak `map_shared` when `residual` climbs).
  2. Increase `/proc/vm/stats` read buffer in `memgov_agent.c` (and `read_total_bytes()` in `memgov.c`) from 4 KiB to **16 KiB** single `read()` with truncation check; also parse `vmem_avail`, `cache_object`, `pmem_xdom_page`, and `pmem_xdom_contig` (physical fragmentation telemetry) in `memgov-agent`.
  3. Make `list_shm()` recurse `/dev/shmem` subdirectories (bounded depth 4, no symlink loops) so `/dev/shmem/slogger2` and `/dev/shmem/pci` are visible.
  4. Add on-demand `DCMD_PROC_MAPINFO` scanner (`scan_shm_mapinfo()`, invoked only on `--probe shm` or incident analysis): group all `MAP_SHARED` regions by `(dev, ino)` across `/proc/*/ctl`, match named `/dev/shmem` entries, tag unmatched regions as `SHM_ANON`, compute deduplicated unique physical SHM and per-PID PSS (`size / mapper_count`).
- **Verification:** Unit tests in `memgov_agent_test.c` + bare-metal `SHM_ANON` 16 MiB test proving exact PID attribution and `shared_memory` root-cause classification.

#### 1.3 Add Per-Process `RLIMIT_AS` Containment for SHM & Thread-Stack Leaks
- **Files:** [src/memgov/memgov_state.h](../src/memgov/memgov_state.h), [src/memgov/memgov_policy.h](../src/memgov/memgov_policy.h), [src/memgov/memgov.c](../src/memgov/memgov.c)
- **Changes:**
  1. Extend journal entries (`memgov_state.h`) to save/restore original `RLIMIT_AS` alongside `RLIMIT_DATA` and `RLIMIT_FREEMEM`.
  2. Add config knob `freeze.as_margin_mib` (default `4` MiB; `0` disables).
  3. On `FREEZE`, read `as_stats.map_size` bytes and enforce both `RLIMIT_DATA = rlimit_data + freeze_margin` and `RLIMIT_AS = map_size + as_margin`. Restore both on unfreeze/exit/recovery.
- **Verification:** Bare-metal tests: (a) `SHM_ANON` leak loop blocked per-PID (`ENOMEM`) without tripping peer processes; (b) `pthread_create` stack leak blocked (`ENOMEM`); (c) frozen `nav-maps`/`assistant`/`memload` stay alive and signal-responsive; (d) `SIGKILL` of `memgov` restores both `RLIMIT_DATA` and `RLIMIT_AS`.

---

### Phase 2: Least-Privilege Security, Real-Time Determinism & Fail-Safe Guard (P0 — Pure C11)

#### 2.1 True Non-Root Drop via `procmgr_ability()` Allowlist
- **Files:** [src/memgov/memgov.c](../src/memgov/memgov.c), [src/memgov/memgov_guard.c](../src/memgov/memgov_guard.c)
- **Changes:**
  1. Add `--uid <uid>` / `--gid <gid>` (default non-root `qnxuser` / `1000`; `--stay-root` for debug only). Pre-create/chown `/dev/shmem/memgov.state` (`0660`) and `/dev/memgov` before dropping privileges.
  2. Replace `drop_abilities()`'s 15-item root denylist with the bare-metal-verified 8-ability `PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AOP_LOCK` allowlist + `PROCMGR_ADN_NONROOT | PROCMGR_AOP_DENY | PROCMGR_AOP_LOCK | PROCMGR_AID_EOL` + `setgid`/`setuid`. (Optionally test `PROCMGR_AOP_SUBRANGE` on `SIGNAL` on bare metal; keep only if `kill(pid, 0)` remains functional.)
  3. Emit `uid` and `abilities_locked: true` in `start` telemetry.
- **Verification:** `pidin` confirms non-root `uid`; full bare-metal integration suite passes on root and `qnxuser` workloads; `fork()` and `MEM_PEER` fail with `EPERM`.

#### 2.2 Real-Time Dispatch Hardening in `memgov`
- **Files:** [src/memgov/memgov.c](../src/memgov/memgov.c)
- **Changes:**
  1. **Zero post-init heap allocation:** Replace `calloc`/`free` in `ocb_calloc`/`ocb_free` with static `struct mg_ocb ocb_pool[64]` + bitmap; replace `malloc` in `build_status()` with static `status_buf[32768]`.
  2. **Batched journal + cached identity:** Keep journal fd open permanently; use 256-entry table CRC32; batch `save_state()` **once** (write-ahead) per `mg_decide()` / batch wave instead of once per `prlimit()`; skip redundant `refresh_identity()` when `(pid, start_ns)` is already cached (keep mandatory `DCMD_PROC_INFO` check before `kill()`).
  3. **Pure `O(1)` `DCMD_MEMGOV_POLICY`:** Remove synchronous `run_rules(now, "request", now)` from `DCMD_MEMGOV_POLICY` (directly eliminates the 100 ms soak RPC `ETIMEDOUT` spikes). Run rules only on event edges (`CODE_PROC_CREATE`, `CODE_FREE`, `CODE_TICK`, `DCMD_MEMGOV_REQUEST`).
  4. **Exact one-shot `timer_t` grant deadlines:** Add `CODE_GRANT_DEADLINE` pulse armed to `min(g->deadline) - now` whenever a grant waits, eliminating 500 ms tick quantization on 10 ms grant timeouts.
  5. **Scaling & footprint:** Raise `MAX_PROCS` to `512` with `procs_dropped` counter; flag `"truncated":true` if `emit_sample()` hits `LINE_CAP` (prioritizing managed/growing processes); shrink `RING_CAP` from `256` to `64` (saves 1.5 MiB wired RAM).
- **Verification:** Bare-metal 10-process freeze wave <150 µs; 10 ms `DCMD_MEMGOV_REQUEST` times out in 10–15 ms; 10-minute 3-app soak records **0** `DCMD_MEMGOV_POLICY` timeouts (`errno=260`).

#### 2.3 Fail-Safe Static Fallback & RT Hardening in `memgov-guard`
- **Files:** [src/memgov/memgov_guard.c](../src/memgov/memgov_guard.c), [src/memgov/memgov_proc.h](../src/memgov/memgov_proc.h)
- **Changes:**
  1. **Safe static fallback on crash/restart exhaustion:** Add `--fallback-tiers normal:N,bg:B` (or read from config). When `memgov` dies or hits `max_restarts`, always clear stuck per-process `RLIMIT_DATA`/`RLIMIT_AS` freezes so no app stays deadlocked — **but preserve (or apply) safe static `RLIMIT_FREEMEM` tiers** instead of dropping the system to unprotected unlimited RAM during a crisis!
  2. Remove `calloc()` from `spawn_memgov()` (use stack/static `char *argv_buf[64]`).
  3. Raise `memgov-guard` RT priority to `22` (above `memgov`'s `21`) when permitted.
  4. In `write_status()`, avoid `O_TRUNC` before `write()` on `/dev/shmem/memgov-guard.status` (`O_WRONLY | O_CREAT` + `pwrite(..., 0)` + `ftruncate(fd, n)` — remember `/dev/shmem` has no `rename()`).
- **Verification:** Bare-metal fault test: kill `memgov` under active pressure → verify frozen `RLIMIT_DATA` is cleared while static `RLIMIT_FREEMEM` tiers remain enforced until `memgov` recovers.

---

### Phase 3: Unified Control Plane, Heap Diagnostics & Pre-Tier Reclaim (P1 — Pure C11)

#### 3.1 Unify External Control onto Fenced `LEASE2` + `COMMAND`
- **Files:** [src/memgov/memgov_api.h](../src/memgov/memgov_api.h), [src/memgov/memgov.c](../src/memgov/memgov.c), [src/memgov/memgovctl.c](../src/memgov/memgovctl.c), [src/agent/memgov_agent.c](../src/agent/memgov_agent.c)
- **Changes:**
  1. Add `MG_CMD_SET_PROC` (per-PID `RLIMIT_DATA` + optional `RLIMIT_AS`, checked against `start_ns`) and `MG_CMD_BATCH` (up to 8 atomic ops validated together, single batched journal commit) to fenced `DCMD_MEMGOV_COMMAND`.
  2. Remove hardcoded `strcmp(lease.holder, "ai-live")` and unfenced `DCMD_MEMGOV_LIVE_PLAN` / legacy `DCMD_MEMGOV_LEASE` once clients migrate in Phases 4–5.
  3. Update `memgovctl stream --commands` to speak fenced `LEASE2` + `COMMAND`.
- **Verification:** Unit + live tests verifying stale `epoch`/`nonce` or reused PID (`start_ns` mismatch) is rejected on `SET_PROC` and `BATCH`.

#### 3.2 Wire `mallinfo()` Heap Fragmentation Reporting in `libmemgov.h`
- **Files:** [src/libmemgov/libmemgov.h](../src/libmemgov/libmemgov.h), [src/demo/memload.c](../src/demo/memload.c), [src/agent/memgov_agent.c](../src/agent/memgov_agent.c)
- **Changes:**
  1. Add `memgov_report_heap(int fd)` helper in `libmemgov.h` calling `mallinfo()` (`arena`, `uordblks`, `fordblks`) and sending `DCMD_MEMGOV_HINT`.
  2. Add `--pattern frag` to `memload.c` (16,384 × 1 KiB alloc, free 16,383 leaving 1 tail block pinned, call `memgov_report_heap()`) to reproduce and verify QNX 8.0 heap-arena retention live.
- **Verification:** Bare-metal `memgov-agent` classifies `memload --pattern frag` as `heap_fragmentation` with ~17 MiB `fordblks`.

#### 3.3 Rule-Miner Donor Safety, Pre-Tier Advisory Reclaim & Dynamic `ota-agent`
- **Files:** [src/supervisor/memgov_supervisor.c](../src/supervisor/memgov_supervisor.c), [src/memgov/memgov.c](../src/memgov/memgov.c), [config/memgov-sdv.conf](../config/memgov-sdv.conf), [config/memgov-supervisor.conf](../config/memgov-supervisor.conf), [src/sdv/ota_agent.c](../src/sdv/ota_agent.c)
- **Changes:**
  1. Replace synthetic `donor_glob()` (`m*s`) with explicit comma-separated donor names (`map-tiles,media-thumbs`) or `@cooperative`; set safe default `promote.min_shadow_hits = 3` (keep `--demo-fast` for `1`).
  2. Add optional `level.advisory` `FREE_MEM` trigger below `tier.background` that nudges cooperative donors to trim cold caches *before* `RLIMIT_FREEMEM` silently rejects background allocations. Tighten `config/memgov-sdv.conf` tiers (`tier.background = 940`, `tier.normal = 960`) so kernel tiers actively protect `CRITICAL` (`970`).
  3. Poll `DCMD_MEMGOV_POLICY` between OTA segments in `src/sdv/ota_agent.c` instead of startup-only.

---

### Phase 4: Language Consolidation Part 1 — Eliminate Python & Redundant PowerShell Sprawl

#### 4.1 Port Image ELF/IFS Verification to C11
- **Create:** `src/tools/memgov_img_audit.c` (portable C11, zero external libs, ~180 LOC: parses ELF64 `PT_DYNAMIC`/`DT_NEEDED`/`DT_STRTAB` + IFS startup assertions).
- **Delete:** `image/scripts/audit_elf.py`, `image/scripts/validate_image.py`.
- **Replace remaining `image/scripts/*.py`:** Convert `configure.py` (131 LOC) to PowerShell (`Expand-Archive` + regex replace) and fold `virtual_test.py` / `virtual_ssh_test.py` into `scripts/qemu-target.ps1` so `image/` requires **0 Python**.

#### 4.2 Retire Legacy Python Advisor/Benchmark Stack & `shadow_main.rs`
- **Delete** (preserving committed evidence under `docs/evidence/` and `docs/sessions/`):
  - `host/{live_advisor,multi_advisor,qnx_shadow_compare,policy_benchmark,multi_benchmark,benchmark_dashboard,recording_io,power_activity,qemu_serial,advisor_contract,openai_shadow,studio_openai_advisor}.py` and `host/benchmark_dashboard.html`
  - `scripts/advisor/*.{py,ps1}` (30 files) and `scripts/manual/*.{py,ps1}` (4 files)
  - `tests/test_*.py` (12 files)
  - `host/memgov-studio/src/shadow_main.rs` (only existed as a Python↔Rust bridge)
- **Keep needed functionality in C/C++:** Optional OpenAI advice already runs in C11 inside `memgov-supervisor` via `curl` (no Python). Replace `docs/evidence/multi-benchmark/verify.py` with a `--verify-evidence` mode in `src/tools/memgov_learn_report.c` (C11) if still needed.

#### 4.3 Consolidate PowerShell Scripts (43 → ~6 Thin Scripts)
- Keep only thin Windows host scripts: `scripts/build-qnx.ps1`, `scripts/build-host.ps1`, `scripts/deploy.ps1`, `scripts/test-memgov.ps1`, `scripts/run-experiments.ps1` (unifying `run-sdv`, `run-learning`, `run-battery`, `ram-sweep`, `demo`), `scripts/qemu-target.ps1`, plus `image/build-and-flash.ps1`. Keep root `Makefile` in sync for Linux/macOS/WSL.
- **Optional 4.4:** Port `src/workloads/{memory_workload.cpp,*.hpp}` (1,334 LOC) to ~550 LOC C11 **only if** 100% pure-C QNX target (zero `libstdc++`) is desired; otherwise keep as C++17 aligned with Phase 5.

---

### Phase 5: Language Consolidation Part 2 — Port `host/memgov-studio` (Rust → C++17 + Native HiGHS)

Eliminates `rustc`, `cargo`, `good_lp`, `libclang`, and `bindgen` completely.

#### 5.1 CMake C++17 Project Layout (`host/memgov-studio/`)
- **Dependencies (C/C++ only):** `g++`/`clang++` (C++17), **HiGHS C++** via CMake (`find_package(HIGHS)` or pinned `FetchContent`, calling `Highs.h` directly — no FFI), single-header `nlohmann/json.hpp` (or `src/common/mg_json.h`), and generated `web_index.h` from `web/index.html` at CMake build time (zero Python).
- **Networking:** Portable ~250-line Winsock2 (`-lws2_32`) / POSIX socket HTTP/1.1 server keeping identical `/api/*` endpoints so `web/index.html` needs **zero UI rewrites**.

#### 5.2 Module Mapping (19 Rust Files → 8 C++17 Modules)

| Old Rust Module(s) | New C++17 Module | Key Upgrade During Port |
|---|---|---|
| `optimizer.rs` | `src/model.{hpp,cpp}` | Add `rlimit_data` and cooperative `reclaimable` awareness |
| `ml_advisor.rs` | `src/ml_forecaster.{hpp,cpp}` | 4-expert causal Hedge + `ProfileBank` **fed directly into HiGHS MILP** (replaces limited 3-process grid search!) |
| `solver.rs` | `src/solver.{hpp,cpp}` | Native `Highs` C++ API + warm start + pure-C++ fallback when `-DWITH_HIGHS=OFF` |
| `control.rs`, `store.rs`, `session.rs` | `src/control.{hpp,cpp}` | Unified **fenced `LEASE2` + `COMMAND`** (`epoch`, `nonce`, `SET_PROC`, `SET_TIER`, `RECLAIM`, `BATCH`) |
| `http.rs` | `src/http.{hpp,cpp}` | Embedded `web/index.html`, same-origin protection, identical REST API |
| `sdv.rs`, `report.rs`, `bench.rs` | `src/report.{hpp,cpp}` | `sdv-report`, `report`, `bench`, `plms` + explicit **Domain RAM in use** metric |
| `scenario.rs`, `experiment.rs`, `capacity.rs`, `elastic.rs`, `footprint.rs` | `src/scenarios.{hpp,cpp}` | Keep active `battery`/`replay`/`optimize`; drop dead sprint subcommands |
| `main.rs`, `advisor.rs` | `src/main.cpp` | Clean CLI + optional direct `curl` OpenAI helper; delete `shadow_main.rs` & `manual_advisor.rs` |

#### 5.3 Parity Verification & Cleanup
- Port unit tests to `host/memgov-studio/tests/studio_test.cpp`.
- Verify `sdv-report`, `bench`, and `forecast-bench` match existing committed session metrics within `0.1 MiB` before deleting `Cargo.toml`, `Cargo.lock`, `.cargo/`, and `src/*.rs`. Update `Makefile` (`make studio`) and `scripts/build-host.ps1`.

---

### Phase 6: Final Bare-Metal Validation, Static-`RLIMIT_FREEMEM` Ablation & Doc Sync

1. **Full Bare-Metal Suite (`qnx-amd.local`):** Run all host C/C++ unit tests + live QNX integration checks (including new `RLIMIT_DATA` freeze-gap, `RLIMIT_AS` SHM/stack containment, non-root `uid`, `memgov-guard` static-tier fallback, `SHM_ANON` attribution, `mallinfo()` fragmentation, 10 ms grant deadline, and 10-minute soak with **0** `DCMD_MEMGOV_POLICY` timeouts).
2. **4-Arm Benchmark Matrix (`n = 3` repeats, Seed 7 & Seed 99, unified OpenSSL 3 + `zlib` `ota-agent`)**:
   - `uncoordinated` (plain QNX, no limits)
   - `static-rlimit` (**NEW:** static QNX `RLIMIT_FREEMEM` tiers only, no cooperative reclaim / grants / learned rules — directly answers *"what does `memgov` add over plain static `prlimit`?"*)
   - `static` (static cache partitioning sized to worst-case sum)
   - `memgov` (full cooperative reclaim + grants + active `tier.background` + `level.advisory` + learned rules)
   - Record critical allocation failures, p50/p95/p99/max latency, Domain RAM mean/peak, OTA progress, map hit rate, assistant quality, and middleware CPU/RAM overhead.
3. **ARM64 (`aarch64le`) Parity:** Rebuild `make qnx ARCH=aarch64le` (`-Werror`) and verify `as_stats.*`, `RLIMIT_AS`, and non-root `procmgr_ability()` on QNX 8.0 `aarch64le` if target/QEMU is available.
4. **Documentation & Pitch Alignment:**
   - Update [README.md](../README.md) SDV headline table to lead with **Domain RAM in use** (e.g., `3,236 → 2,876 MiB`) with `soc-carveout` footnoted; reconcile all test counts.
   - Update [docs/research.md](../docs/research.md) with verified QNX 8.0 findings (`RLIMIT_AS` on `MAP_SHARED`/`MAP_STACK`, `PROCMGR_AID_RCONSTRAINT` doc discrepancy + `_SC_RCT_MEM=-1`, `MALLOC_ARENA_CACHE_*` deprecation, `POSIX_MADV_DISCARD_NP` no-op, `SHMCTL_REVOCABLE` semantics).
   - Update [docs/architecture.md](../docs/architecture.md) and [docs/submission.md](../docs/submission.md) to reflect the unified **C11 + C++17** stack and anchor the pitch on the four proven properties: **Protection, Efficiency over static limits, Predictive Intelligence, and Fail-Safe Resilience**.

---

## 5. Explicitly Deferred / Rejected Items (Do Not Build Before Dec 15)

- **Full `memgov` Memory Broker (`shm_create_handle` + `SHMCTL_REVOCABLE` + `_IO_MMAP`):** Revoking SHM delivers `SIGSEGV` unless every client implements fault-safe handlers, and physical RAM is only freed on `close(fd)`. Keep as documented future research.
- **Replacing `memgov-guard` with QNX HAM (`ham`):** HAM is not on the target image and does not manage `memgov`'s `prlimit` journal or static-tier fallback.
- **Standalone MPC rewrite or LLM in the real-time loop:** Feeding `ml_forecaster` into HiGHS MILP (Phase 5.2) already forms a constrained receding-horizon predictive controller; 30-job benchmarks already proved LLMs belong strictly out-of-band.
- **Hardware DMA / Typed-Memory Camera Fragmentation Demo:** Target x86_64 laptop lacks a hardware DMA camera typed-memory pool; `PROCMGR_EVENT_CONTIG_ALLOC_FAIL` + `pmem_xdom_*` telemetry covers physical fragmentation observability without fake hardware mocks.
- **Optional P2 stretch (only after Phase 6):** `tracelogger` ring snapshot on `CRITICAL` transition for Momentics IDE post-mortem export.

---

## 6. Execution Checklist

- [x] **Phase 1.1:** `as_stats.rlimit_data` freeze & policy headroom + `RLIMIT_FREEMEM` rounding check (bare metal: `data_gap` check in the 65/65 run)
- [x] **Phase 1.2** The agent reads `as_stats.map_shared` and matches named shared objects via `DCMD_PROC_MAPINFO`.
- [ ] **Phase 1.2 remaining** Add 16 KiB `/proc/vm/stats` (`vmem_avail`/`pmem_xdom_*`), recursive `/dev/shmem`, `DCMD_PROC_MAPINFO` `SHM_ANON`/PSS
- [x] **Phase 1.3:** Journaled per-PID `RLIMIT_AS` containment on freeze/SHM/stack leaks + bare-metal test (65/65 run)
- [x] **Phase 2.1:** Non-root `procmgr_ability()` 8-ability allowlist + `setuid` + bare-metal verification (6 uid-1000 checks in the 65/65 run)
- [ ] **Phase 2.2:** Zero hot-path heap, batched journal, pure `DCMD_MEMGOV_POLICY`, one-shot `timer_t` grant deadlines, `MAX_PROCS=512`, `RING_CAP=64`
- [x] **Phase 2.3** Guard fallback to static tiers passed two checks in the 65/65 run.
- [ ] **Phase 2.3 remaining** Verify priority 22, remove `calloc` on spawn and replace the `O_TRUNC` status write.
- [ ] **Phase 3.1:** Unified fenced `LEASE2` + `COMMAND` (`SET_PROC` + `BATCH`); retire unfenced `"ai-live"` bypass
- [ ] **Phase 3.2:** `memgov_report_heap()` (`mallinfo()`) in `libmemgov.h` + `memload --pattern frag` verification
- [ ] **Phase 3.3:** Explicit rule-miner donor list + `level.advisory` pre-tier reclaim + tightened `memgov-sdv.conf` + dynamic `ota-agent`
- [x] **Phase 4.1–4.2:** Python retired (2026-12-12): image tools ported to PowerShell, advisor/benchmark tree, 22 advisor/manual `.ps1` wrappers and `shadow_main.rs` deleted, evidence verifier and OpenAI advisor ported into the studio; see the deviations below
- [ ] **Phase 4.3:** consolidate the remaining 25 `.ps1` into ~6 (not done)
- [x] **Phase 5.1, 5.3:** `host/memgov-studio` ported Rust → C++17 + native HiGHS, 71 tests at port time, parity checked on the archived sessions; Rust/Cargo tree deleted (2026-12-12)
- [ ] **Phase 5.2 upgrades:** ML forecaster fed into the MILP, `rlimit_data` in the model, fenced `COMMAND` in the studio (not done: the port is one-to-one)
- [x] **Phase 6** Document the existing 65/65 bare-metal run, 48/48 earlier Arm64 run and the two drive seeds. Update the README and host test counts.
- [ ] **Phase 6** Archive a 10-minute soak with zero RPC timeouts and rerun the expanded suite on x86_64 and Arm64.
- [ ] **Phase 6** Add the `static-rlimit` baseline and repeat all four policies three times per seed with the same OTA workload. Existing static cache partitions answer a different question.
- [ ] **Phase 6** Sync research and architecture notes with the results of those additional tests.

---

## 7. Deviations Log

- **2026-12-12, Phase 4.1.** The image tools (`configure`, `audit_elf`, `validate_image`, `virtual_test` +
  `virtual_ssh_test`) were ported to PowerShell, not C11: they run on the Windows build host next to
  `image/build-image.ps1`, which already needs PowerShell. Their outputs were checked byte for byte against
  the Python originals (the generated buildfiles, `operator.pub`, `image.json`, the audit report), a flipped
  byte is caught by both, and the QEMU check passed 11/11. `build-image.ps1 -Virtual` runs the QEMU check.
- **2026-12-12, Phase 4.2.** `docs/evidence/multi-benchmark/verify.py` became `memgov-studio
  verify-evidence` (C++), not a mode of `memgov_learn_report.c`: it needs ZIP reading and SHA-256, which
  the studio already has. It reproduces CPython's float sums and `statistics.mean` exactly, gives the same
  verdict as `verify.py` on all 4 archives and rejects the same tampered files.
- **2026-12-12, Phase 4.2.** Kay's Python OpenAI advisor for the studio became `memgov-studio
  advisor-openai` (same contract, strict schema, key on curl's stdin). On 2026-12-13 it became `advisor-api`
  (the old name still works) and, with the supervisor, accepts any OpenAI-compatible endpoint (`--api
  responses|chat`, `--base-url`, `--key-env`); the default stays OpenAI with `gpt-6.1-terra`, the model of the
  archived campaigns.
- **2026-12-12, Phase 4.2.** `tests/test_ai_modes.py` became `tests/memgov_ai_modes_test.c` (run by
  `build-host.ps1` and `make test`). The manual lab's launcher (which needed an external QEMU template) was
  replaced by `scripts/target/manual-lab.sh`, installed by `deploy.ps1` ([manual-demo.md](manual-demo.md)).
- **2026-12-12, Phase 5.2.** The studio kept its Rust module layout (one `.cpp` per former module) so
  every command could be compared with the Rust output before the Rust tree was deleted; the module
  merges and the upgrades listed in 5.2 were not done.
- **2026-12-13, Phase 5.3.** Regenerating the bench found a port bug: in `forty-apps` the processes hold
  more than the RAM left, and the C++ cast of that negative free RAM to an integer was undefined (Rust
  saturates it to 0), so the case scored 78,958.5 instead of 261,478.5. Fixed in `bench.cpp`; the new test
  `preloaded_cases_score_as_archived` fails without the fix. No other float-to-integer cast in the studio
  can see a negative value (checked by hand; `-Wfloat-conversion` finds no implicit ones). With the fix,
  the current policy and the grid score exactly as in the Rust bench; the MILP plans are better
  (12 processes: 8,339.8 vs 23,743.5) because the C++ build reaches the 0.5% gap where the Rust build
  stopped at the 0.8 s limit ([bench.md](sessions/bench.md)).
- **2026-12-13, merge of `origin/main`.** Kay had ported in parallel; the two ports were compared and
  the better one kept each time. Kept from Kay: the C cache workload (`memory_workload.c`,
  `bounded_cache.h`, `buffer_pool.h`, `telemetry.h`, `mt19937.h` and their C tests, replacing our C++
  ones; target code stays C), the integration suite as one C program (`tests/memgov_integration_test.c`,
  extended here with the 17 checks the PowerShell suite had added, so it is the full 65), the standalone
  runtime `memgov-run` with its test, the C grid solver in the supervisor (`solver=1`) with its golden
  test, fenced `MEMGOV_OP_SET_CAP`, `scripts/target.ps1` and `deploy.ps1 -Standalone`. Kay's C tests
  were written against an older memgov: they expected journal format 3 and exact RLIMIT_DATA caps, and
  now accept `MGSTATE 4` and the cap minus `data_gap`, as the PowerShell suite did. Not kept: Kay's
  Python and Rust changes (both languages are gone here), the Studio benchmark view and the
  `scripts/advisor`/`scripts/manual` runners that needed the retired Python harness, and `target.ps1`'s
  `manual` backend for the same reason. The supervisor's and the studio's model advisor now take any
  OpenAI-compatible endpoint (`ai.provider=api`, `ai.api=responses|chat`, `ai.base_url`, `ai.key_env`;
  studio `advisor-api --api/--base-url/--key-env`), tested against mocked Responses and Chat
  Completions servers. `image/flash.ps1`'s inline Python writer became `image/scripts/usb_writer.cpp`,
  which also checks that every volume it dismounts lies on the disk it writes; it was tested by writing
  the image to files only.
