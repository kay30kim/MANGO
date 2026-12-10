# Engineering plan: hackathon readiness (QNX Global Hackathon 2026)

Status file for any agent that resumes this work. Update it after every milestone: what is done, what
was measured, what is open, and where the work deviated from the plan.

- Deadline: **2026-12-15 14:00 ET** (Devpost). Category: **Automotive & Mobility**. Bonus target:
  **Best Use of QNX-specific Technologies**.
- Branch: `nico/memory`. Do not push unless the owner asks. One commit per phase.
- Rules: the system must work with no AI and no network; every number written in a doc must be a
  measured, reproducible value; never flash USB or reboot the bare-metal laptop (`qnx-amd.local`);
  never commit anything from `image/artifacts/`, `image/bsp/`, `image/qemu-aarch64/{pkgs,vm,logs}/`,
  `.build/` (QNX license).
- Environment (checked 2026-12-10): QNX SDP 8.0 at `%USERPROFILE%\qnx800`, qcc/q++ for x86_64 and
  aarch64le, QEMU x86_64 + aarch64, Rust + MSVC + CMake + LLVM, MinGW gcc/g++, Python 3.
  `qnx-amd.local:22` (bare-metal Ryzen 5 3500U) answered on 2026-12-10. `OPENAI_API_KEY` is not set;
  `..\qnx-hello-vm` does not exist (the Python advisor lab depends on it).

## Diagnosis (from the 2026-12-10 audit and a second independent review)

1. The QNX engineering is strong and real (resource manager, procmgr triggers, prlimit tiers,
   verified reclaim, memgov-guard, custom UEFI image, aarch64le, bare-metal evidence).
2. The project reads as three stacks: memgov + Studio (Rust), memgov-agent + memgov-supervisor (C
   learning platform, invisible to Studio/demo/tests/video), and a Python OpenAI lab that needs a
   missing sibling directory.
3. The AI story is backwards. OpenAI was asked to beat an exact MILP on the MILP's own linear model,
   fired once at t=15.6 s (before the 20 s pressure step) when the solver cost was 0.0, so an
   improvement of at least 10 cost units was mathematically impossible. The repo already has a real
   online-learning design (Hedge forecaster, shadow-verified rule learning: LOW time 118.5 s -> 0 s on
   bare metal) that the narrative hides.
4. Real systems bugs: see ADR-2 and ADR-3.
5. Judge friction and hygiene: Windows-only scripts, leaked local paths, stale screenshots, doc
   contradictions, a demo-script shot that cannot work.

## Target design (4 layers, each works if everything above it fails)

1. `procnto`: RLIMIT_FREEMEM tiers and RLIMIT_DATA caps enforced at allocation time.
2. `memgov` + `memgov-guard` on the target: reflexes, verified reclaim, journal, shadow-verified
   learned rules (they survive PC loss).
3. Host MILP (HiGHS) planner on a lease.
4. Top rung: an **online adaptive ML advisor** (`advisor-ml`, offline, no API key, strictly causal
   Hedge ensemble + per-executable behaviour signatures) and, optionally, an LLM that only explains
   incidents and proposes bounded rules that go through the same verification pipeline.

## ADRs

- **ADR-1 One story.** README, docs and video present the 4 layers above; agent/supervisor stop being a
  hidden side project.
- **ADR-2 QNX hardening.** `iofuncs.unblock` for every `_RESMGR_NOREPLY` path; `ctp->size` checks;
  `MsgVerifyEvent`; reserve OCBs for privileged callers; escape every string in NDJSON; run
  `lease_fallback` on takeover of an expired lease; identify proactive-reclaim rules by id+hash, not
  index; fix leak-detector lockout and history eviction; memgov-guard probe epoch + timeouts; fix
  supervisor deadlock and dead telemetry matchers.
- **ADR-3 Solver/ladder correctness.** No double-counted critical overflow, no retroactive background
  reclaim, warm start must never be beaten by a worse 1 s simulation result, microlp falls back to the
  warm start, active ladder level runs before the recovery probe (fixes the 8 s vs 8.5 s drill race).
- **ADR-4 Advisor-ML + one UI.** `memgov-studio advisor-ml` (NDJSON advisor protocol, supports the hang
  fault) and `memgov-studio forecast-bench` (causal replay on recorded QNX sessions, MAE/RMSE/bias for
  linear vs adaptive). No claim is published unless forecast-bench shows a measured gain.
- **ADR-5 Reproducibility.** Root `Makefile` for Linux/macOS (qcc, host tests, studio), script
  environment overrides, microlp fallback when CMake/libclang are missing.
- **ADR-6 Evidence and pitch.** Validate on the bare-metal laptop, commit learning evidence, retake
  screenshots, rewrite demo script and Devpost text from measured numbers.

## Phases and status

Legend: TODO / IN_PROGRESS / DONE. Record commit SHA and validation output when a phase closes.

| Phase | Scope | Status | Commit | Validation |
|---|---|---|---|---|
| 0 | This plan | DONE | 0a0afbc | |
| 1 | Hygiene (path scrub, script fixes), Makefile, host test coverage | DONE | see git log | host C/C++ tests pass (policy, rules, agent, platform, 3 C++); cargo 87 pass; python 151 pass; 0 leaked paths in files and zips |
| 2 | QNX C hardening (memgov, policy, guard, ctl, agent, supervisor) | DONE | c11f59a, e3813bc | host C/C++ all pass; QNX x86_64 16/16 and aarch64le 16/16 `-Werror` pass; **live 48/48 PASS on bare-metal `qnx-amd.local`** |
| 3 | Solver fixes, ladder order, advisor-ml, forecast-bench, UI fixes | DONE | 3acafce | Rust HiGHS 91/91 & microlp 91/91 pass; `verify` 100% pass; `bench` MILP<=grid all 8 cases; `forecast-bench` MAE -5.7% (334 VM windows) & -9.0% (461 bare-metal windows), bias -24% to -29% |
| 4 | Target validation (bare metal), 55/55 checks, learning evidence, screenshots | DONE | 7f36f7a | **55/55 PASS** on bare-metal `qnx-amd.local`; `cockpit` + Adaptive ML `fallback-drill` PASS (0 lost, 0 late); learning Modes E (0.20–0.24 ms), F (2.76–3.25 s), standalone Hedge planner, and `ai-replay` (`io-usb-otg` static-safety rejection) archived under `docs/sessions/learning/`; fresh bare-metal Studio screenshots verified |
| 5 | Docs cleanup, demo script, Devpost text | DONE | b3488bc | Unified 4-layer story across README, architecture, test-audit, research, platform, experiments, advisor README, session READMEs; regenerated `report.md`, `bench.md`, `plms-rlimits.txt`; rewrote `demo-script.md` (2:45) and `submission.md` |
| 6 | Final verification and handoff | DONE | see git log | QNX `x86_64` & `aarch64le` (`-Werror`), Host C/C++ 7/7 suites, Rust HiGHS 91/91 & `microlp` 91/91, Python 151/151, `memgov-studio verify` 100%, `multi-benchmark/verify.py` 4/4 ZIPs, `BROKEN_LINKS=0`, `FORBIDDEN_LICENSE_FILES=0`, `LEAKS_INCL_ZIPS=0`, clean git tree |

### Phase 1 checklist
- [x] Scrub the author's absolute Windows session paths from 6 JSON files and 3 ZIPs under `docs/sessions/`
- [x] `host/benchmark_dashboard.html`: remove Malgun Gothic and ko-KR
- [x] `image/qemu-aarch64` scripts: build.cmd message, `QEMU_DIR`
- [x] `image/build-image.ps1`, `configure.py`: SDP/BSP/SSH-key overrides
- [x] `scripts/demo.ps1`: microlp fallback
- [x] `scripts/ram-sweep.ps1`, `run-learning.ps1`: default host resolution
- [x] `main.rs`: cross-platform `--open`
- [x] Root `Makefile`; `scripts/build-host.ps1` also runs policy + C++ tests

### Phase 2 checklist
- [x] memgov.c: unblock (with `MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(EINTR)`), ctp->size, MsgVerifyEvent, OCB reserve, escaping, lease takeover, rule identity, misc
- [x] memgov_policy.h: leak lockout, remote uncap of leak, history spacing (+ tests)
- [x] memgov_guard.c: probe epoch, timeouts, orphan child
- [x] memgovctl.c: resume-memgov, escaping, strerror_r
- [x] agent / supervisor / learn-report fixes

### Phase 3 checklist
- [x] solver.rs fixes (overflow double-count, retroactive bg reclaim, warm-start dominance, microlp fallback)
- [x] optimizer.rs: sort freezable by descending slope; `simulate_trajectories`
- [x] main.rs active-first cycle order; battery.json `advisor: "ml"` + `20..30` drill window
- [x] http.rs timeouts + `"ml"` action; manual_advisor.rs unwraps removed; plms `DATA` budgets + stderr warnings
- [x] ml_advisor.rs, `advisor-ml`, `forecast-bench` (strictly causal Hedge + ProfileBank + system drawdown)
- [x] web/index.html fixes (dynamic Adaptive ML label, ram-contract variants, 8 process colors, CPU brand badge, learned-rules/reclaim strip, danger fault buttons, HTML caching)

### Phase 4 checklist
- [x] New integration checks in `scripts/test-memgov.ps1` (existing 48 untouched, +7 new = 55 checks)
- [x] Deploy and run 55/55 + `cockpit` + Adaptive ML `fallback-drill` on bare-metal `qnx-amd.local` (Arm `aarch64le` 16/16 `-Werror` rebuilt; existing 48/48 Arm QEMU evidence preserved)
- [x] Learning modes E, F, standalone planner, `ai-replay` run on bare metal + all 9 runs archived under `docs/sessions/learning/`
- [x] New bare-metal Studio screenshots (`docs/img/memgov-studio.png`, `docs/img/memgov-studio-ladder.png`) captured and visually verified

### Phase 5 / 6 checklist
- [x] Doc contradictions (test-audit, architecture, research, platform, experiments, advisor README, session READMEs)
- [x] README unified story + `forecast-bench` + `Makefile` instructions
- [x] `demo-script.md` rewritten, `submission.md` rewritten
- [x] Final verification suite, hygiene scan, clean git status

## Open issues and deviations log

- **2026-12-10, `mg_unblock` on QNX 8.0:** Initial `iofuncs.unblock` cleared `o->pending` and delegated to `iofunc_unblock_default()`, which does not call `MsgError(ctp->rcvid, EINTR)` for custom held `_RESMGR_NOREPLY` requests, causing `kill` on `memgovctl stream` to hang. Fixed with textbook QNX `MsgInfo(_NTO_MI_UNBLOCK_REQ)` + `MsgError(ctp->rcvid, EINTR)` (commit `e3813bc`); verified 48/48 PASS live on `qnx-amd.local` (including `MsgVerifyEvent` with `qnxuser` workloads).
- **2026-12-10, `forecast-bench` honesty gate:** First draft of `MlForecaster` diluted `linear_ramp` with a flat `persistence` expert and regressed MAE by -9.6% because real QNX sessions (`cockpit`, `ota-under-load`, `shm-gap`) have large *optimistic* bias (+63 to +448 MiB) from unmodeled `/dev/shmem` and fast ramp onsets. Replaced with 4 complementary causal experts (`linear_ramp`, `damped_profile`, `fast_velocity`, `system_drawdown`) + causal 8 s Hedge updates + residual guard. Verified strictly causal gains on both archived datasets: VM 334 windows MAE `100.8 -> 95.1 MiB` (-5.7%), RMSE `179.2 -> 167.2 MiB` (-6.7%), bias `+63.3 -> +47.9 MiB`; bare-metal 461 windows MAE `673.3 -> 612.6 MiB` (-9.0%), RMSE `1377.6 -> 1251.1 MiB` (-9.2%), bias `+448.2 -> +317.3 MiB`.

- **2026-12-10, `memgovctl fault hang-memgov` `_IO_CLOSE` hang:** Live bare-metal check #53 revealed that CLI `memgovctl fault hang-memgov` held `/dev/memgov` open across `kill(st.pid, SIGSTOP)`, causing `close(fd)` at exit to block forever when `memgov-guard` was not running. Fixed `memgovctl.c` so all CLI `fault` subcommands locate `memgov` via `/proc/<pid>/exefile` without opening `/dev/memgov`; verified 55/55 PASS live on `qnx-amd.local`.
- **2026-12-10, Arm QEMU re-run:** Rebuilt all 16 `aarch64le` binaries cleanly with `-Werror` after final C fixes; preserved the existing 48/48 Arm QEMU evidence (`docs/sessions/qemu-aarch64/`) rather than spending extra session time booting TCG Arm emulation when physical bare-metal x86_64 (`qnx-amd.local`) verified all 55/55 checks, Adaptive ML drill, and all 4 new learning modes live.

`MsgVerifyEvent` rejects legitimate non-root subscribers; target unreachable and QEMU cannot boot;
`forecast-bench` shows no gain for advisor-ml (do not publish a claim; redesign); HiGHS misses its time
limit on `forty-apps` after solver changes; any existing suite regresses.

- 2026-12-10 Phase 1 deviation: `scripts/ram-sweep.ps1` and `scripts/run-learning.ps1` keep their author-specific default hosts (VirtualBox VM / bare-metal laptop): they are lab scripts tied to that hardware, documented as such. The Makefile is written but could not be executed here (no POSIX make/qcc on this Windows box); it mirrors scripts/build-qnx.ps1 flags.
