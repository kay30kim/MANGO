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

## Follow-up: measured feedback and full scenario coverage (2026-12-14)

- Successful historical hypotheses now carry observed outcomes only for a matching AI candidate ID, version and body. Candidate IDs are content-derived and identical proposals reuse the persisted candidate. Legacy records with no version remain readable but receive no attributed outcomes.
- New AI-origin promotions require at least four shadow hits and zero false alarms, or a higher configured hit floor. Deterministic mining retains its configured criteria. This is a guardrail, not a safety proof; already-active rules are not automatically demoted by the new promotion threshold.
- Studio now distinguishes forecast windows containing sent proposals or recorded applied decisions from windows with no such recorded intervention. This is observational analysis, not a counterfactual estimate. The offline ML ensemble was worse in aggregate than the linear baseline (326.1 vs 317.4 MiB MAE over 432 windows), and stays out of the controller.
- Ten physical scenario variants passed 50/50 unchanged acceptance checks across two runs. The initial RAM contract invocation failed because it used an incompatible mode; the corrected adaptive variant passed 9/9. The runner now rejects unresolved workload variables before connecting. See [scenario results and forecast comparison](sessions/strategic-followup/README.md).
- Studio: 59/59; all ten host C suites passed on the final build, including 62/62 advisor and 92/92 solver checks. Updated supervisor and advisor cross-builds passed on x86_64 and ARM64. No ARM64 runtime claim.
- Real-provider execution remains unverified: no curl on the target PATH and no exported OpenAI API key in the SSH environment. The changes do not introduce a tactical model, change the live MILP's forecast model, or complete end-to-end Studio fencing or general application health rollback.
- Final targeted x86_64 physical strategic-advisor suite: 74/74, including mocked HTTP and local providers. The earlier full physical suite was 251/251 before this follow-up; it was not rerun in full after these targeted changes.
- Fresh-KB SDV learn run, seed 99, six 80-second cycles on AMD QNX: 6/6 camera manoeuvres within two seconds (max 112 ms), zero CRITICAL episodes, 0/144 denied grants, 3 missed cluster frames, 4/6 uploads with 32 uploader memory errors. The deterministic miner activated a 36 MiB reclaim rule and left a 710 MiB candidate in shadow; the experiment was not a success on every service metric. The archived seed-99 reactive run also completed 4/6 uploads (31 allocation errors), whereas the pretrained seed-7 rule completed 6/6. These are different policies/builds, not a controlled fresh-learning A/B comparison. No new 6/6 upload or hard real-time guarantee is claimed. The final two version-attribution checks affect only the optional external-AI history path, disabled in this SDV run. [Recorded report](sessions/strategic-followup/sdv-learn-seed99.md).
