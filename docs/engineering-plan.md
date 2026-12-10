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
| 2 | QNX C hardening (memgov, policy, guard, ctl, agent, supervisor) | DONE | see git log | host C/C++ all pass (incl. new hardening tests); QNX x86_64 16/16 and aarch64le 16/16 build cleanly with -Werror |
| 3 | Solver fixes, ladder order, advisor-ml, forecast-bench, UI fixes | TODO | | |
| 4 | Target validation (bare metal + Arm), new checks, learning evidence, screenshots | TODO | | |
| 5 | Docs cleanup, demo script, Devpost text | TODO | | |
| 6 | Final verification and handoff | TODO | | |

### Phase 1 checklist
- [ ] Scrub the author's absolute Windows session paths from 6 JSON files and 3 ZIPs under `docs/sessions/`
- [ ] `host/benchmark_dashboard.html`: remove Malgun Gothic and ko-KR
- [ ] `image/qemu-aarch64` scripts: build.cmd message, `QEMU_DIR`
- [ ] `image/build-image.ps1`, `configure.py`: SDP/BSP/SSH-key overrides
- [ ] `scripts/demo.ps1`: microlp fallback
- [ ] `scripts/ram-sweep.ps1`, `run-learning.ps1`: default host resolution
- [ ] `main.rs`: cross-platform `--open`
- [ ] Root `Makefile`; `scripts/build-host.ps1` also runs policy + C++ tests

### Phase 2 checklist
- [x] memgov.c: unblock, ctp->size, MsgVerifyEvent, OCB reserve, escaping, lease takeover, rule identity, misc
- [x] memgov_policy.h: leak lockout, remote uncap of leak, history spacing (+ tests)
- [x] memgov_guard.c: probe epoch, timeouts, orphan child
- [x] memgovctl.c: resume-memgov, escaping, strerror_r
- [x] agent / supervisor / learn-report fixes

### Phase 3 checklist
- [ ] solver.rs fixes + warm-start dominance + microlp fallback
- [ ] optimizer.rs: sort by slope; censored demand
- [ ] main.rs cycle order; battery.json drill window
- [ ] http.rs timeouts; manual_advisor.rs unwraps; plms budgets
- [ ] ml_advisor.rs, `advisor-ml`, `forecast-bench`
- [ ] web/index.html fixes (labels, ram-contract variants, >4 procs, platform badge, rules strip)

### Phase 4 checklist
- [ ] New integration checks in `scripts/test-memgov.ps1` (existing 48 untouched)
- [ ] Deploy and run on `qnx-amd.local`; Arm re-run
- [ ] Learning modes E, F, planner, ai-replay with committed evidence
- [ ] New screenshots

### Phase 5 / 6 checklist
- [ ] Doc contradictions (test-audit, architecture, research, platform, experiments, advisor README, session READMEs)
- [ ] README unified story + Makefile instructions
- [ ] demo-script.md rewritten, submission.md rewritten
- [ ] Final verification suite, hygiene scan, clean git status

## Open issues and deviations log

(Append here. Format: date, what, why, decision.)

## Re-plan triggers

`MsgVerifyEvent` rejects legitimate non-root subscribers; target unreachable and QEMU cannot boot;
`forecast-bench` shows no gain for advisor-ml (do not publish a claim; redesign); HiGHS misses its time
limit on `forty-apps` after solver changes; any existing suite regresses.

- 2026-12-10 Phase 1 deviation: `scripts/ram-sweep.ps1` and `scripts/run-learning.ps1` keep their author-specific default hosts (VirtualBox VM / bare-metal laptop): they are lab scripts tied to that hardware, documented as such. The Makefile is written but could not be executed here (no POSIX make/qcc on this Windows box); it mirrors scripts/build-qnx.ps1 flags.
