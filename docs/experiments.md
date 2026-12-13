# Experiments: learned rules, distributed supervision, network failure

Every number in this document is an exact value computed from memgov's own telemetry by
`memgov-learn-report`, or read from the supervisor's event log. Compact, path-scrubbed evidence for
every run below (`report.md`, `report.json`, `meta.json`, `summary.json`, `signals.ndjson`, and
filtered `supervisor-events.ndjson`) is committed under
[`docs/sessions/learning/`](sessions/learning/); full raw streams (`stream.ndjson`) are written
locally to `measurements/learning/<run>/`.

## Setup

| | |
|---|---|
| Target | bare metal: AMD Ryzen 5 3500U laptop, QNX OS 8.0.0 booted from USB, 7122 MiB visible to QNX (`qnx-amd.local`) |
| PC | Windows 11, same LAN; the supervisor is built with MinGW gcc 16.1 |
| memgov policy | [`config/memgov-learned.conf`](../config/memgov-learned.conf): LOW below 25 % free (exit 30 %), CRITICAL below 12 % (exit 15 %); the tile services have a 16 MiB budget and run on grants |
| Workload | [`scripts/target/burst-scenario.sh`](../scripts/target/burst-scenario.sh), described below |
| Harness | [`tools/experiments/run-learning.ps1`](../tools/experiments/run-learning.ps1) `-Mode <m>`; one fresh knowledge base per run unless `-Kb` names one |

### The workload: a recurring incident

**Fill.** `hmi-app` holds RAM for the whole run. The harness sizes it so that free RAM before each
burst is about 36 % (3358 MiB on this target).

**Each iteration:**

1. Two cooperative tile services, `map-tiles` and `media-thumbs`, fill a 384 MiB cache each. They
   serve a short busy phase, then stay idle with the cache declared reclaimable.
2. 10 s later `map-updater` starts. 2 s after its start it jumps to 1024 MiB for 12 s.
3. The iteration ends; the next one starts 20 s later.

Without help, the burst takes free RAM from about 36 % to about 21 %, below memgov's LOW threshold
(25 %), for about 12 s. memgov's own policy reacts to LOW: it warns, and tightens tiers. It never
asks the idle caches for their memory, because it has no reason to before pressure. Asking earlier
is what a learned rule can do.

### What is measured, per iteration (`memgov-learn-report`)

An iteration starts at the `map-updater` start that memgov records, and lasts 30 s.

| Column | Meaning |
|---|---|
| min free | the lowest free RAM memgov sampled (2 Hz), and its share of total |
| LOW ms / CRIT ms | time memgov spent at LOW / CRITICAL (from its level decisions) |
| rule | `fired` (active rule acted), `would` (shadow rule would have acted), `-` |
| credited | MiB that donors released and memgov verified (its private-memory drop), within the iteration |
| fails | allocation failures reported by `map-updater` |

## Modes

| Mode | Where the supervisor runs | AI | Network | What it shows |
|---|---|---|---|---|
| plain | none (memgov alone) | — | — | the baseline: what memgov's policy does without learning |
| rules | none: memgov loads a ruleset learned earlier | — | none | the target keeps and applies validated rules with no agent, supervisor or PC |
| A | on the target | none | none | the full learning loop on one machine |
| C | on the PC, over ssh | none | LAN | the same loop, distributed |
| D | on the PC, killed after iteration 4 | none | lost | network failure: the target keeps the rules it validated |
| E | on the PC | none | link process killed (SIGKILL) | link loss: how fast the lease is released and taken back |
| F | on the PC | none | link process stalled (SIGSTOP) | a hung link: lease expiry, fencing of the stale controller |
| B | on the PC | OpenAI | LAN | AI consultation |

## Results

Unless stated otherwise:

* each run has 10 iterations, with a fresh knowledge base;
* the planner is off (`plan=0`), so that every proactive reclaim comes from a learned rule; the
  planner is measured on its own below;
* all runs use the same fill (3358 MiB), donors (2 × 384 MiB) and burst (1024 MiB).

### Baseline (plain): memgov alone

`learn-20261209-152031-plain`

| it | min free MiB (%) | LOW ms | CRIT ms | rule | credited MiB | fails |
|---:|---:|---:|---:|:---:|---:|---:|
| 1 | 1473 (20.7%) | 12000 | 0 | - | 0 | 0 |
| 2 | 1473 (20.7%) | 12000 | 0 | - | 0 | 0 |
| 3 | 1473 (20.7%) | 12000 | 0 | - | 0 | 0 |
| 4 | 1473 (20.7%) | 12000 | 0 | - | 0 | 0 |
| 5 | 1473 (20.7%) | 11500 | 0 | - | 0 | 0 |
| 6 | 1473 (20.7%) | 11499 | 0 | - | 0 | 0 |
| 7 | 1473 (20.7%) | 12000 | 0 | - | 0 | 0 |
| 8 | 1473 (20.7%) | 11999 | 0 | - | 0 | 0 |
| 9 | 1476 (20.7%) | 11499 | 0 | - | 0 | 0 |
| 10 | 1473 (20.7%) | 12000 | 0 | - | 0 | 0 |

10 of 10 iterations entered LOW, for 118 497 ms in total. None reached CRITICAL. No allocation
failed: the burst fits, but it leaves the system under pressure for 12 s each time. memgov never
asked the idle caches for memory, because nothing asked it to make room.

### A: the whole loop on the target (no network, no AI)

`learn-20261209-151007-A-noplan-r2`

| it | min free MiB (%) | LOW ms | CRIT ms | rule | credited MiB | fails |
|---:|---:|---:|---:|:---:|---:|---:|
| 1 | 1464 (20.5%) | 12000 | 0 | - | 0 | 0 |
| 2 | 1464 (20.5%) | 12000 | 0 | - | 0 | 0 |
| 3 | 1471 (20.6%) | 11499 | 0 | would (shadow) | 0 | 0 |
| 4 | 2237 (31.4%) | 0 | 0 | fired | 768 | 0 |
| 5 | 2237 (31.4%) | 0 | 0 | fired | 759 | 0 |
| 6 | 2237 (31.4%) | 0 | 0 | fired | 724 | 0 |
| 7 | 2237 (31.4%) | 0 | 0 | fired | 768 | 0 |
| 8 | 2237 (31.4%) | 0 | 0 | fired | 757 | 0 |
| 9 | 2237 (31.4%) | 0 | 0 | fired | 768 | 0 |
| 10 | 2237 (31.4%) | 0 | 0 | fired | 737 | 0 |

What happened, from the supervisor's log:

1. **Iterations 1 and 2.** Each iteration is an incident. The investigator names it
   `demand_burst:map-updater:level_low`, with confidence 95: "map-updater started 1999 ms before and
   grew 1026 MiB".
2. **After incident 2** (support 2), the miner proposes
   `when started(map-updater,5000) then reclaim(m*s,768) cooldown 24`.
   * `m*s` is the least general glob that covers both idle donors (`map-tiles`, `media-thumbs`).
   * 768 MiB is what they held reclaimable.
   * 24 s is half the 48 s between the two incidents.

   The rule passes grammar, static safety and replay (2 of 2 incidents) and is deployed in shadow
   (ruleset 1, persisted on the target).
3. **Iteration 3.** memgov reports `rule_would_fire` 500 ms after map-updater's start. The incident
   follows 1586 ms later, so the agent records a hit. The supervisor promotes the rule (1 hit,
   0 false alarms, Wilson lower bound 0.207) and memgov accepts it as active: it has fired in shadow
   here (ruleset 2).
4. **Iterations 4 to 10.** The rule acts every time.

   | Step | Time after map-updater's start |
   |---|---|
   | rule fires | 499.4–500.8 ms |
   | both donors' verified releases acknowledged | 534.5–537.2 ms |
   | the burst first appears in a memgov sample | 1999–2500 ms |

   Free RAM bottoms out at 31.4 % instead of 20.5 %, and memgov never enters LOW. The agent reports
   each active firing as `no_incident` (7 of 7).

Totals: 3 of 10 iterations at LOW (35 499 ms), against 10 of 10 (118 497 ms) in the baseline. All 3
were the learning iterations.

**First attempt, kept because it found a defect** (`learn-20261209-145944-A-noplan`). The miner
then used a fixed 60 s cooldown. The burst recurred every 48 s, so after promotion the active rule
was still in cooldown at every other start: it acted in iterations 5, 7 and 9 (no LOW, 31.4 % free)
and missed 4, 6, 8 and 10 (LOW, 20.5 % free). That is 7 of 10 iterations at LOW, 82 998 ms. The
miner now derives the cooldown from the observed recurrence (commit c8a2db1); the run above uses
that version.

### rules: the learned ruleset alone, no agent, no supervisor, no PC

`learn-20261209-153001-rules` starts memgov with the knowledge base that run A left on the target
(`-r kb/ruleset.mgr`) and nothing else: no agent, no supervisor, no network.

| it | min free MiB (%) | LOW ms | CRIT ms | rule | credited MiB | fails |
|---:|---:|---:|---:|:---:|---:|---:|
| 1 | 2247 (31.5%) | 0 | 0 | fired | 747 | 0 |
| 2 | 2247 (31.5%) | 0 | 0 | fired | 757 | 0 |
| 3 | 2246 (31.5%) | 0 | 0 | fired | 768 | 0 |
| 4 | 2246 (31.5%) | 0 | 0 | fired | 768 | 0 |
| 5 | 2247 (31.5%) | 0 | 0 | fired | 768 | 0 |
| 6 | 2246 (31.5%) | 0 | 0 | fired | 768 | 0 |
| 7 | 2246 (31.5%) | 0 | 0 | fired | 768 | 0 |
| 8 | 2246 (31.5%) | 0 | 0 | fired | 768 | 0 |
| 9 | 2247 (31.5%) | 0 | 0 | fired | 756 | 0 |
| 10 | 2246 (31.5%) | 0 | 0 | fired | 768 | 0 |

0 of 10 iterations at LOW. The rule fired in all 10, 499.6–500.0 ms after the start. The ruleset
is a CRC-checked file, and memgov loads it as active, because the rule was validated on this target
before it was persisted. This is the autonomy the platform is built for: what was learned keeps
working on a target that has nothing else running.

### C: the same loop with the supervisor on the PC (no AI)

`learn-20261209-153946-C`: memgov-supervisor runs on the Windows PC (MinGW build) and reaches the
agent over `ssh root@qnx-amd.local memgov-agent --link`.

* Iterations 1–3 (learning): LOW for 11 999–12 000 ms each, minimum 1490–1507 MiB (20.9–21.2 %).
* After incident 2 the miner proposes the same rule, sized from this run's donors:
  `reclaim(m*s,729)`.
* In iteration 3 the rule fires in shadow, then it is promoted.
* Iterations 4–10: the rule fires every time, 729 MiB credited each time. The minimum is
  2198–2234 MiB (30.9–31.4 %), with no LOW.

Totals: 3 of 10 at LOW (35 499 ms). That is the same outcome as A: where the supervisor runs does
not change what is learned.

### D: the PC is lost after iteration 4

`learn-20261209-154924-D`: the same setup as C. After iteration 4 the harness kills the PC side, the
supervisor and its ssh link, with no goodbye. Iterations 5–10 then run with no supervisor anywhere.

* The rule was learned and promoted in iterations 1–3, as in C.
* When the link closed, the agent released the PC's lease. memgov logged `fallback`: "lease released
  by sup-pc (primary)", after 196 renewals, and returned to its own policy.
* Iterations 5–10: the rule kept firing (6 of 6, 720–726 MiB credited). Minimum 2203–2245 MiB
  (30.9–31.5 %), no LOW.

The validated rule lives in memgov and in the target's knowledge base, not in the supervisor, so
losing the network changes nothing for the incidents that were already learned. Learning a new rule
would wait until a supervisor is back. (The report's "fallback after" column for the `pc_lost`
marker has no meaning: that marker has no target timestamp.)

### E: target-side link process killed (`SIGKILL`, 3 repeats)

[`learn-20261210-152820-E`](sessions/learning/learn-20261210-152820-E/): `memgov-supervisor` runs on
the PC over SSH. Three times in a row, after `sup-pc` holds the fenced lease, the harness sends
`SIGKILL` to `memgov-agent --link` on the target and records the signal time on QNX's monotonic clock
(`memgov-agent --signal`).

| repeat | signal | fallback after (ms) | memgov's reason |
|---:|---|---:|---|
| 1 | `SIGKILL` | **0.238** | lease released by sup-pc (primary) |
| 2 | `SIGKILL` | **0.199** | lease released by sup-pc (primary) |
| 3 | `SIGKILL` | **0.209** | lease released by sup-pc (primary) |

When the link process dies, `memgov-agent` immediately sees EOF on its Unix socket and releases the
fenced lease in **0.20–0.24 ms** (median **209 µs**). In all 3 repeats the PC supervisor reconnected
and reacquired the fenced lease cleanly.

### F: target-side link process stalled (`SIGSTOP`, 3 repeats)

[`learn-20261210-152930-F`](sessions/learning/learn-20261210-152930-F/): same setup, but the harness
sends `SIGSTOP` to `memgov-agent --link` (simulating a half-open / stalled network with no TCP FIN or
RST). After 10 s the harness sends `SIGCONT`; the resumed stale link sees EOF and any late message
is fenced by memgov's `(epoch, nonce)`.

| repeat | signal | fallback after (ms) | memgov's reason |
|---:|---|---:|---|
| 1 | `SIGSTOP` | **2,761.8** | lease expired: no renewal from sup-pc for 3495 ms |
| 2 | `SIGSTOP` | **3,175.8** | lease expired: no renewal from sup-pc for 3374 ms |
| 3 | `SIGSTOP` | **3,251.9** | lease expired: no renewal from sup-pc for 3311 ms |

memgov expires the 3,000 ms lease on its own 500 ms tick (2.76–3.25 s after the stall, depending on
time since the last renewal), reverts remote policy changes, and fences the stalled controller.

### Standalone Hedge planner (`plan=1 miner=0`, no learned rules)

[`learn-20261210-153427-A-planner`](sessions/learning/learn-20261210-153427-A-planner/): Mode A on
bare metal with the supervisor's standalone aggregate free-RAM Hedge forecaster enabled (`plan=1`)
and the rule miner disabled (`miner=0`), 4 iterations.

| it | min free MiB (%) | LOW ms | CRIT ms | by planner MiB | fails |
|---:|---:|---:|---:|---:|---:|
| 1 | 1512 (21.2%) | 12000 | 0 | 0 | 0 |
| 2 | 1464 (20.6%) | 12000 | 0 | 0 | 0 |
| 3 | 1468 (20.6%) | 12000 | 0 | 0 | 0 |
| 4 | 1677 (23.5%) | 11499 | 0 | 164 | 0 |

In iteration 4 the aggregate trend planner proactively reclaimed 164 MiB (verified credited), lifting
minimum free RAM by +213 MiB (20.6% → 23.5%), but still entered LOW for 11.5 s because a sudden
1,024 MiB step happens faster than an aggregate free-RAM trend can predict. Comparing this directly
with Mode A (`0 ms LOW`, `2,237 MiB` free) demonstrates why precursor-triggered learned rules
(`when started(map-updater,5000) then reclaim(m*s,768)`) are required for step bursts.

### AI gate end-to-end verification (`ai.provider=replay`, labelled `replay`)

[`learn-20261210-153128-C-ai-replay`](sessions/learning/learn-20261210-153128-C-ai-replay/): Mode C
with `miner=0` and `ai.provider=replay` feeding [`tests/fixtures/ai-replay.ndjson`](../tests/fixtures/ai-replay.ndjson)
(explicitly labelled `replay`, never live model output), 3 iterations:

* **Incident 1 (`novel: true`):** `ai_gate` consulted the provider once (`consults: 1`). Round 1
  requested 2 typed probes (`history`, `profiles`), executed by `memgov-agent` on the laptop.
* **Round 2 proposed 2 rules:**
  * `ai-1-1`: `when growth(map-updater,2000) > 256 then reclaim(m*s,512) cooldown 60` → passed
    grammar, static safety, and replay (1/1 incidents), deployed to live QNX `memgov` as **shadow**
    (`ruleset 1 installed`, persisted to target KB).
  * `ai-1-2`: `when level >= low then freeze(io-*)` → **rejected by static safety**
    (`"action target io-* matches io-usb-otg, which is protected"` — a live QNX USB driver on the
    laptop).
* **Incidents 2–3 (`novel: false`):** `ai-1-1` fired in shadow during iteration 2 with `lead_ms: 0`
  (`during_incident`, too late to prevent LOW, so it was **not** promoted to active), and `ai_gate`
  skipped 2 redundant AI consultations (`gate_skips: 2`, `reason: "explained_deterministically"`).

### Learning from demand profiles (delivery-van drive)

The incident miner above learns from what memgov-agent snapshots when an incident opens. In the
delivery-van drive ([sdv-experiment.md](sdv-experiment.md)) the incidents last 10 to 30 ms, so the
2 Hz snapshot shows their aftermath, not their cause. memgov-supervisor therefore also profiles
every program start: the peak private memory in the following 30 s, and which elastic processes
held reclaimable memory at that moment. From these profiles it mined
`when started(fleet-sync,5000) then reclaim(nav-maps,710)`, which went through replay (2/2
incidents), shadow (stop 4) and promotion in run `sdv-20261212-145438-learn`. Loaded from the
start, it removed every refused allocation of the uploader (22 → 0) and 3 of the 4 pressure
episodes. Evidence: [sessions/sdv/](sessions/sdv/).

### Committed evidence index

| Run | Mode | Evidence |
|---|---|---|
| `learn-20261209-152031-plain` | Baseline (memgov alone) | [sessions/learning/learn-20261209-152031-plain/](sessions/learning/learn-20261209-152031-plain/) |
| `learn-20261209-151007-A-noplan-r2` | Mode A (on-target learning) | [sessions/learning/learn-20261209-151007-A-noplan-r2/](sessions/learning/learn-20261209-151007-A-noplan-r2/) |
| `learn-20261209-153001-rules` | Autonomous ruleset (offline) | [sessions/learning/learn-20261209-153001-rules/](sessions/learning/learn-20261209-153001-rules/) |
| `learn-20261209-153946-C` | Mode C (distributed over SSH) | [sessions/learning/learn-20261209-153946-C/](sessions/learning/learn-20261209-153946-C/) |
| `learn-20261209-154924-D` | Mode D (PC killed after it 4) | [sessions/learning/learn-20261209-154924-D/](sessions/learning/learn-20261209-154924-D/) |
| `learn-20261210-152820-E` | Mode E (`SIGKILL` link, 3 repeats) | [sessions/learning/learn-20261210-152820-E/](sessions/learning/learn-20261210-152820-E/) |
| `learn-20261210-152930-F` | Mode F (`SIGSTOP` link, 3 repeats) | [sessions/learning/learn-20261210-152930-F/](sessions/learning/learn-20261210-152930-F/) |
| `learn-20261210-153427-A-planner` | Mode A standalone Hedge planner (`plan=1 miner=0`) | [sessions/learning/learn-20261210-153427-A-planner/](sessions/learning/learn-20261210-153427-A-planner/) |
| `learn-20261210-153128-C-ai-replay` | Mode C AI gate replay (`ai.provider=replay`) | [sessions/learning/learn-20261210-153128-C-ai-replay/](sessions/learning/learn-20261210-153128-C-ai-replay/) |
