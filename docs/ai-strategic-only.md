# Strategic AI only — final refactor

## Runtime architecture

Studio is a deterministic MILP controller (HiGHS, grid warm start) and telemetry/replay tool. The QNX supervisor runs the local deterministic solver and rule miner, and alone may consult an optional strategic model provider. The QNX Resource Manager remains the final policy authority. The tactical adapter source files, CLI paths, dashboard controls, planner rung and runtime state are removed; historical recordings and their SHA-256 verifier remain supported. Previous source and retired adapter tests remain reproducible from Git at 3ebce1b. The adaptive ML ensemble remains only in the offline forecast benchmark, not a controller or input to live MILP.

The solver now validates its output against bounds, managed-process eligibility and caps before proposing a policy. Studio also checks the latest sample, governor generation, process start time and policy ownership before sending changes. This is a host-side stale-state check, not atomic end-to-end fencing for the legacy Studio stream. QNX's existing enforcement and lease fallback remain authoritative. The former AI-specific health-trial gate was not applied to every solver cycle: it required synthetic application reports that general QNX workloads may not provide. General per-application service-health rollback and a fully fenced Studio transport are future hardening work.

## Strategic escalation and memory

The model is consulted only behind the unresolved/failure gate: timeout, denied grant, termination, contiguous allocation failure or severe unexplained incident. Novelty alone is insufficient. A denied grant is treated conservatively as evidence of an unsatisfied memory request, not proof of a missed application deadline. All enabled legacy AI modes share the same gate. Cooldown, hourly quota and provider-disabled mode still apply.

Each incident includes up to eight typed governor log events (denied grants, contiguous allocation failures, termination, reclaim acknowledgment and rejected control decisions during the incident). It carries only allowlisted event kinds and bounded numeric/errno data, not arbitrary application messages, file paths, shell commands or environment secrets. Probes remain bounded and typed. This is memory-domain log analysis, not a general-purpose QNX system/application log collector.

The supervisor persists up to 64 consultation records in sup-ai.kb, with atomic replacement and CRC-32 integrity checks. At startup it reloads them; up to three successful matching historical hypotheses are included in subsequent requests explicitly as untrusted context. Model answers contain a diagnosis, confidence, typed probes, candidate rules, and up to three improvements (200 characters each) that are recorded only, never executed. Older replay responses without improvements are compatible. Proposed rules still undergo grammar/safety checks, historical replay and shadow observation before activation. A model cannot set caps/tiers directly or run commands.

## Validation on Yoga and qnx-amd

- First refactor 3ebce1b: full physical QNX regression passed 248 checks (83 integration, 105 standalone, 60 advisor).
- Final refactor: physical QNX regression passed 251 checks (83 integration, 105 standalone, 63 strategic advisor). Target x86_64 and ARM64 cross-builds of modified C programs passed with -Werror; ARM64 runtime was not exercised.
- Ten host C suites passed, including the agent log-ring regression, escalation modes and 51 strategic advisor checks. Studio built and all 58 remaining tests passed. Adapter-specific tests retired with the adapter implementation; deterministic policy validation, fallback, stale identity, HTTP origin and archived evidence verification remain covered.
- QNX real-provider smoke blocked: curl was not available in PATH and OPENAI_API_KEY was not exported in the SSH environment. No credentials were printed and no paid request was made. Native provider and HTTP protocol tests used mock fixtures, not real model output.

The last published stable commit before this work was 1d1a3fc. Existing user documentation edits were preserved and excluded from the refactor commits.

## Live scenario regression

- Cockpit managed, sessions/20261214-060023-cockpit-managed: 5/5 expectations passed; 3600/3600 frames on time, zero lost to memory, 15 MILP cycles, median 16.922 ms.
- Fallback drill managed, sessions/20261214-060157-fallback-drill-managed: 5/5 expectations passed; 5278/5278 reported frames on time, zero lost to memory, one solver fallback and recovery, two lease fallbacks, one governor restart, 19 MILP cycles, median 28.512 ms. Combined battery exited 0; report sessions/20261214-060355-battery.
- Replay escalation and durable improvements: 23 checks passed. The two targeted scenarios do not constitute a rerun of the remaining eight battery scenarios or the separate eight-minute SDV experiment.
