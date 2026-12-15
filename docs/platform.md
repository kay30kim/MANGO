# The MANGO platform: distributed, autonomous, optionally AI-assisted

MANGO already governs RAM on one QNX target: classes, budgets, pressure levels, verified reclaim, a
journal and a fallback ladder. This document describes the layer built on top of it:

* evidence about where memory goes and why incidents happen;
* a knowledge base that survives restarts and disconnections;
* rule learning with a verification pipeline;
* supervisory control that can run on the target or on another computer;
* optional AI consultation.

The [protocol](protocol.md) and the [experiments](experiments.md) have their own documents.

## Principles

1. **The target keeps final authority.** MANGO re-checks everything it is told (bounds, tokens,
   time-to-live, grammar, activation guard) and can always act alone.
2. **Network-independent enforcement.** MANGO formats records in a bounded ring and handles
   devctls. Socket work, external providers and optimization run in other processes.
3. **Location is configuration.** The supervisor is one portable C program. Whether it runs on the
   target or on a PC is decided by one line (`link=`), not by a different implementation.
4. **Rules are data, never code.** Whatever proposes a rule — an operator, the deterministic miner or
   an AI model — can only combine a fixed set of bounded conditions and actions. Each rule goes
   through the same verification, and only the target can activate it, after it was seen working
   in shadow there.
5. **AI is optional and outside the loop.** Without a key, without a network, or with the AI wrong,
   the platform works the same; the AI only adds explanations and candidate rules to verify.

## Components

```mermaid
flowchart LR
  subgraph target["QNX target"]
    memgov["memgov<br/>(resource manager, RT path)<br/>policy, leases, learned rules"]
    agent["mango-agent<br/>evidence, incidents, investigator,<br/>knowledge base, protocol endpoint"]
    kb[("knowledge base<br/>ruleset.mgr (CRC)<br/>incidents, fingerprints,<br/>profiles, rule stats")]
    supT["mango-supervisor<br/>(configuration A)"]
    apps["applications<br/>(libmemgov: budgets,<br/>grants, reclaim)"]
  end
  subgraph pc["engineering PC (configurations B, C)"]
    supP["mango-supervisor<br/>lease, forecast, planner,<br/>miner, verification, AI gate"]
    ai["AI provider<br/>(openai via curl, command, replay)"]
    studio["mango-host (MILP, battery, API)<br/>mango-studio (UI)"]
  end
  apps <-- "devctl, pulses" --> memgov
  memgov -- "telemetry ring<br/>(DCMD_MEMGOV_STREAM)" --> agent
  agent -- "LEASE2, COMMAND, RULES<br/>(devctl, token-checked)" --> memgov
  agent <--> kb
  memgov -- "loads at start" --> kb
  supT <-- "mgp/1 over a Unix socket" --> agent
  supP <-- "mgp/1 over ssh<br/>(mango-agent --link)" --> agent
  supP --> ai
  studio -- "mangoctl stream / live plan (existing)" --> memgov
```

| Component | Where | Language | Role | New or existing |
|---|---|---|---|---|
| MANGO | target | C | enforcement. Added: fenced lease (LEASE2), fenced commands, learned-rule evaluation with target-side guards, ruleset loading, cached process identity. | existing, extended |
| libmemgov / workloads | target | C | budgets, grants, verified reclaim. The tile services are the cooperative donors. | existing |
| mango-agent | target | C (QNX) | evidence probes, incident detection and investigation, rule-outcome measurement, knowledge base, protocol endpoint, `--link` bridge | new |
| mango-supervisor | target or PC | portable C11 (qcc / MinGW) | lease client (primary, standby, observer), forecaster, planner, miner, verification pipeline, AI gate and providers, supervisor knowledge | new |
| mango-learn-report | PC | portable C11 | exact metrics of an experiment run | new |
| mango-host | PC or target | C++17 | headless: HiGHS MILP planning, recorder, fallback ladder, offline Adaptive ML evaluation (`forecast-bench`), `sdv-report`, `verify-evidence`, battery, HTTP API | integrated |
| mango-studio | PC | C++17 | the web UI: serves the page and relays the host API (no solver) | integrated |

No new language, framework or service was introduced. The C parts share three headers:

* `memgov_rules.h`: the rule language, its parser and its evaluator, compiled into MANGO, the
  agent, the supervisor and the tests;
* `mg_json.h`: a bounded JSON reader and writer;
* `mg_util.h`: atomic and CRC-checked files, time, the line splitter, the Wilson bound.

The investigator is a separate header-only module, `memgov_invest.h`.

## Deployment configurations

```mermaid
flowchart TB
  subgraph A["A: standalone target"]
    a1["memgov + agent + supervisor (local link)"]
  end
  subgraph B["B: target + PC with AI"]
    b1["target: memgov + agent"] <-- ssh --> b2["PC: supervisor + AI provider"]
  end
  subgraph C["C: target + PC, no AI"]
    c1["target: memgov + agent"] <-- ssh --> c2["PC: supervisor"]
  end
  subgraph D["D: link lost"]
    d1["target: memgov + agent<br/>+ validated ruleset"] -. "x" .- d2["PC unreachable"]
  end
```

| | MANGO | agent | supervisor | AI | what the target can still do without the PC |
|---|---|---|---|---|---|
| A | target | target | target (`link=unix:/data/home/root/memgov/agent.sock`) | none | everything |
| B | target | target | PC (`link=ssh ... --link`) | openai (or command) | everything except AI consultation |
| C | target | target | PC | none | everything |
| D | target | target | lost | — | MANGO's policy and every learned rule already validated and stored on the target. Learning new rules pauses until a supervisor is back (one can also run on the target: A). |

Monitoring, enforcement, the kernel-event path, safety checks, local fallback, validation of
authorized actions, the safety-critical rules, telemetry and incident records always stay on the
target. The supervisor's functions — supervisory control, forecasting, planning, mining,
verification, promotion, AI and knowledge management — can run on either side. A target supervisor
(A) and a PC supervisor (C) can be live together; the lease priorities decide which one steers.

## Evidence

mango-agent collects evidence, all bounded and measured on the bare-metal target (7 GiB,
26 processes):

* **Accounting.** `/proc/vm/stats` gives page_count, pages_allocated, pages_free, pages_kernel and
  pages_reserved. On the target, `page_count = allocated + free + kernel + reserved` holds exactly,
  and the `accounting` probe reports `identity_ok`. The residual is `allocated − Σ PRIVATE_MEM −
  Σ /dev/shmem object sizes`, and it is not zero: code, mapped files and kernel-side allocations
  stay in it. Its baseline is learned while the level is OK, and only its growth counts as
  evidence.
* **Shared memory.** `/dev/shmem` holds two kinds of objects:
  * shared-memory objects (`shm_open`; type `S_IFNAM`, tested with `S_TYPEISSHM`);
  * ordinary files written under `/tmp`, which is `/dev/shmem` on these images.

  Both use RAM. For each object, the processes that map it are found with `DCMD_PROC_MAPINFO`, by
  matching the mapping's dev/ino with `stat()`. Verified on bare metal: an 8 MiB object shows
  `mappers: 1` while it is mapped, and `mappers: 0, orphan_candidate: true` after an unmap and
  close without unlink. A full scan of 26 processes takes about 1.8 ms. Shared memory is counted
  once per object and private memory comes from PRIVATE_MEM, which excludes shared mappings, so
  nothing is counted twice.
* **Orphans are never removed automatically.** "No process maps it now" does not prove it is
  unused: a process may hold only a file descriptor, or map it later. The agent reports orphan
  candidates; removing one is an operator decision.
* **Heap fragmentation.** Cooperative processes can report `heap_free` and `heap_arena` (mallinfo)
  through MANGO's report channel. The investigator flags a heap that holds a lot of free memory it
  cannot return.
* **Diagnostics at an incident.** At the trigger, the agent takes accounting, the `/dev/shmem`
  listing and the mapping owners (a few ms). During the incident it keeps MANGO's own per-process
  history: 80 samples × 96 processes.
* **Identity caching.** MANGO reads a process's start time once at discovery and again on exec,
  instead of on every sample.

## Incidents, the investigator and the knowledge base

MANGO's own decisions open an incident: pressure level LOW or CRITICAL, a leak freeze, a
termination, a denied grant, or a failed contiguous allocation. The incident closes after 5 s back at
OK (or after 120 s). The deterministic investigator (`memgov_invest.h`) then names one of a fixed set
of causes — `demand_burst`, `private_leak`, `aggregate_demand`, `shared_memory`,
`orphaned_shared_memory`, `heap_fragmentation`, `unattributed_growth`, `contiguous_allocation` — or
`unexplained`. Each finding includes:

* explained and unexplained bytes;
* a confidence (the share of the consumed memory that is explained);
* the suspects;
* the evidence;
* other causes that also hold;
* a fingerprint `cause:suspect:trigger` that contains no sizes and no pids, so the same incident has
  the same fingerprint across runs and reboots.

The knowledge base on the target (`kb/`):

* `ruleset.mgr`: the validated ruleset MANGO loads at start;
* `incidents.kb`: the last 32 incident records;
* `fingerprints.kb`: recurrence counts;
* `profiles.kb`: per program, the peak, the fastest rise, and the reclaim asked and credited;
* `rulestats.kb`: each rule's measured precision.

Every file is replaced atomically (temporary file, fsync, rename) and ends with a CRC line. A
damaged file is ignored and reported, never trusted.

## Learning: the miner and the verification pipeline

```mermaid
flowchart LR
  inc["investigated incidents<br/>(target)"] --> miner["deterministic miner<br/>(supervisor)"]
  ai["AI proposal (R3)"] --> g
  op["operator rule"] --> g
  miner --> g["1 grammar<br/>(memgov_rules.h)"]
  g --> s["2 static safety<br/>(no critical / protected /<br/>unmanaged target)"]
  s --> r["3 replay on recorded<br/>incidents + start precision"]
  r --> sh["4 shadow on the target<br/>(would_fire, outcome<br/>measured by the agent)"]
  sh --> p["5 promotion: hits >= h,<br/>false alarms <= f;<br/>target guard: fired in shadow here"]
  p --> act["6 active; runtime monitoring:<br/>memgov demotes on flapping<br/>or zero-credit reclaims"]
  act -- "demoted twice" --> dis["disabled"]
```

* **Miner.** A `demand_burst` incident whose suspect had just started (it got its name less than
  `miner.window_ms` + 60 s before the incident) is evidence of a pattern: starting that program
  predicts the burst. When the same program shows this in at least `miner.min_support` incidents,
  the miner proposes:

  ```
  when started(P, 5000) then reclaim(D, M) cooldown <dynamic>
  ```

  * D is the least general glob covering the cooperative donors that held reclaimable memory in
    those incidents. Two literal characters at least; it must not cover P; static safety checks it
    again.
  * M is the smaller of the smallest observed burst and the donors' reclaimable memory.

  If there are no donors, the rule is `note`: an early warning only.
* **Replay.** The supervisor keeps the recorded incidents and evaluates every candidate's conditions
  against them. A rule that would have held in none of them is rejected. For `started()` conditions
  it also uses the supervisor's own count of that program's starts and how many were followed by an
  incident within 30 s: with 4 or more starts, a precision below 50 % is rejected.
* **Shadow.** The rule runs in MANGO in shadow mode. MANGO emits `rule_would_fire` and does
  nothing. The agent judges every firing 30 s later and reports `rule_outcome`: an incident followed
  (a hit, with its lead time) or none (a false alarm).
* **Promotion.** The supervisor promotes on `promote.min_shadow_hits` hits with at most
  `promote.max_false` false alarms (defaults 1 and 0) and records the Wilson 95 % lower bound of the
  precision. MANGO independently refuses to activate a rule that has not fired in shadow on this
  target, with the same id, version and text.
* **Runtime monitoring.** MANGO demotes an active rule to shadow on its own if it flaps (4 firings
  within 2 minutes) or if its reclaims release nothing three times in a row. The agent rewrites the
  persisted ruleset so that a restart does not reactivate it. The supervisor disables a rule demoted
  twice.

The promotion defaults are deliberately lenient, so that a demonstration can learn within a few
iterations. One hit and zero false alarms is weak statistical evidence: the recorded Wilson lower
bound for 1/1 is about 0.21. Shadow-first activation and runtime demotion make a wrong promotion
recoverable. They do not make it impossible. A deployment that values precision over speed should
raise `promote.min_shadow_hits`.

## Forecasting and planning

The supervisor forecasts free RAM `plan.horizon_ms` ahead with a Hedge (multiplicative weights)
mixture of four simple experts: persistence, the 2 s trend, the 10 s trend and a damped trend. Every
forecast is scored when its time comes, the weights are updated, and each score is logged (exact
values: `forecast_check`). When the mixture forecasts free RAM below MANGO's LOW threshold plus a
margin, and MANGO is not already at LOW, the planner sends a fenced `reclaim` command for the
configured donors. The command carries the target-clock time of the sample it was based on and a
2 s time-to-live. The planner is reactive to trends: it cannot see a burst before free RAM starts
to move. That is what learned rules are for.

## AI consultation

* **Gate (deterministic).** A closed incident is sent to the AI only if all of these hold:
  * a provider is configured;
  * an incident has an unresolved recovery or service failure, or is a severe unexplained failure; novelty alone is insufficient;
  * its fingerprint was not consulted within `ai.cooldown_s`;
  * fewer than `ai.max_per_hour` consultations happened in the last hour;
  * no consultation is in progress.

  Every gate decision is logged with its reason.
* **What the model may do.**
  * R1: explain the incident and classify its cause (from the fixed list);
  * R2: ask for up to 3 typed, bounded probes from a fixed list, executed by the agent with its rate
    limits, after which the model gets a second round;
  * R3: propose up to 2 rules in the rule language, which enter the same pipeline as any other
    candidate, starting at grammar.

  The answer must match a strict JSON schema (enforced by the API and checked again locally).
  Incident data is marked as untrusted data, not instructions.
* **What it cannot do.** The model has no shell, no direct access to the target and no
  executable code. It cannot activate anything, and it never sees the lease token.
* **Providers.**
  * `api` (or `openai`): any supported OpenAI-compatible endpoint from the target supervisor. `ai.api=responses` is OpenAI's Responses API (strict JSON schema, store=false, the
    default); `ai.api=chat` is Chat Completions with a strict `response_format` schema, served by OpenAI,
    Gemini, Mistral, Groq, OpenRouter and local servers (Ollama, vLLM, LM Studio, llama.cpp).
    `ai.base_url` is https, or plain http only to this machine; `ai.key_env` names the variable that
    holds the key (empty for a keyless local server); `ai.model` defaults to `gpt-6.1-terra` on OpenAI's
    endpoint and is required elsewhere. It is called through the `curl` program; the key is passed on
    curl's stdin, so it is never in a command line, a file or a log, and failure bodies are never printed.
  * `command`: any local program that reads the request JSON on stdin and prints the answer.
  * `replay`: recorded answers for tests, always labelled `replay` and never reported as AI output.
  * `none`.
* **R4**: up to three bounded engineering recommendations are recorded as advisory text only. Prior hypotheses and measured outcomes for their exact rules are supplied as context; this does not establish causation.

## Safety analysis

| Hazard | Mitigation | Residual risk |
|---|---|---|
| two controllers steer at once (split brain) | lease in MANGO with epoch and nonce; supervisor commands and deployments present the token; Studio still uses a legacy lease and is refused while a fenced lease is live | a controller that holds a valid token can still send bad commands: bounded by MANGO's checks below |
| a stale command arrives late (partition heals) | basis time and TTL on the target clock; token fencing | none known within TTL resolution (one tick) |
| a learned or AI rule hurts a safety-relevant process | actions cannot target critical, protected or unmanaged processes (checked by the supervisor's static safety and by MANGO at every firing); only note, reclaim (cooperative and verified) and freeze (cap at current usage, standard unfreeze policy) exist; nothing irreversible | a freeze can still slow a normal-class program; reclaim makes a cache colder |
| a rule fires too often or does nothing | cooldown per rule; MANGO demotes on flapping or zero credit; the supervisor disables after two demotions | demotion needs 3–4 bad firings first |
| a wrong rule is promoted | shadow first on this target; measured outcomes; target activation guard; promotion thresholds configurable | with the lenient defaults, one coincidental hit can promote a rule (see above) |
| AI prompt injection through process names or probe data | data marked untrusted; strict schema; only typed probes; rules re-verified from grammar up; no direct actions | the model can still be misled into a wrong explanation; explanations are advisory |
| AI unavailable, slow or wrong | the gate never blocks control; the worker thread has a timeout; failures are logged | none for control |
| orphaned shared memory removed wrongly | never removed automatically | the memory stays used until an operator acts |
| knowledge base corrupted | atomic replace with fsync; CRC on every file; damaged files ignored | the knowledge in a damaged file is lost (defaults apply) |
| network loss | agent releases the lease when the link closes; MANGO's lease expires on a stall; validated rules stay on the target | learning pauses without a supervisor (unless one runs on the target) |
| agent or supervisor overload | bounded queues that drop telemetry first; rate-limited probes; 4 controllers at most; MANGO never blocks on readers | telemetry gaps for a slow controller (reported) |

Nothing here is formally verified. The guarantees are the checks listed, the unit tests
(`tests/memgov_rules_test.c`, `tests/memgov_agent_test.c`, `tests/memgov_policy_test.c`) and the
measured experiments.

## Status

| Item | Status |
|---|---|
| fenced lease, fenced commands, legacy-request refusal | implemented; unit-tested; integration suite 65/65 on bare metal |
| rule language, target evaluation, activation guard, runtime demotion, CRC ruleset | implemented; unit-tested (host and target) |
| agent: accounting identity, shm listing, mapping owners, orphan candidates | implemented; verified on bare metal |
| agent: incidents, investigator, knowledge base, rule outcomes | implemented; unit-tested; exercised in the experiments |
| supervisor: lease roles, reconnection, reconciliation, planner, Hedge forecaster | implemented; exercised in the experiments |
| miner and verification pipeline (grammar, static safety, replay, shadow, promotion, demotion) | implemented; exercised in the experiments (docs/experiments.md) |
| AI gate, R1–R3, providers (openai, command, replay) | implemented. Verified end-to-end on bare-metal QNX with the `replay` provider (`tests/fixtures/ai-replay.ndjson`, labelled `replay`: valid rule accepted into shadow, unsafe `freeze(io-*)` rejected by static safety; see `docs/experiments.md`). Live OpenAI runs require `OPENAI_API_KEY` on the host. |
| R4 configuration tuning | proposed, not implemented |
| heap reports from cooperative processes (mallinfo) | the channel exists (MANGO report items); the demo workloads do not report heap statistics yet |
| trace black box (kernel event ring around incidents) | proposed, not implemented |
| formal verification of rules | not claimed |
