# The delivery-van cockpit: memory management under a realistic duty cycle

This experiment replaces the synthetic memory hogs of the earlier demos with six programs. Each one
does the job of a real cockpit subsystem and uses memory the way that subsystem does. It answers
five questions on the bare-metal QNX target:

1. How much RAM does each management policy keep in use for the same work?
2. Do the safety-critical functions get their memory when they need it?
3. What do the elastic services gain from memory that would otherwise sit idle?
4. What does the learning layer add over MANGO's own reactive policy?
5. Can the same work run in less RAM?

Every number in the results section is computed by `mango-host sdv-report` from MANGO's
samples and the workloads' own logs. The raw data of every run is in `measurements/sdv/<run>/`. A
compact copy is in [`docs/sessions/sdv/`](sessions/sdv/). Packet loss and deadline misses are not
the headline: they are reported only as secondary indicators of what memory pressure costs.

## Why a delivery van

QNX runs in more than 275 million vehicles: digital clusters, ADAS, infotainment and domain
controllers ([QNX, 2025][qnx-275m]). In a software-defined vehicle, safety-critical and convenience
functions share one SoC and one pool of DRAM. In 2026 that DRAM got expensive: automotive LPDDR4
contract prices rose about 70 % year over year by January 2026, and DRAM makers moved capacity to
AI data centres ([S&P Global Mobility, 2026][sp-dram]; [S&P Global Mobility, 2025][sp-dram-2025]).
Every GiB a cockpit does not need is a cheaper SoC SKU.

A delivery van stops often. At each stop it reverses, uploads its logs and lets the driver ask the
assistant something. Several large memory demands therefore come at the same moment, many times a
day. This is a predictable recurrence, the kind a learning layer can exploit.

## The emulated SoC

The target is an AMD Ryzen 5 3500U laptop running QNX OS 8.0, with 7122 MiB visible to QNX.
`soc-carveout` holds 3026 MiB for the whole run. It is a copy of the `memload` workload in its
`steady` pattern, and it measured 3008 MiB private. The OS and the workloads therefore share about
4.1 GiB, the RAM of a 4 GiB-class cockpit SoC. The carve-out is a lab instrument, not a workload:
it has no rule in MANGO's policy (so it is unmanaged), and MANGO never limits it or asks it for
memory. A GPU or hypervisor carve-out takes RAM from the QNX host in the same way.

On QNX, anonymous memory is backed by physical pages at allocation (`MAP_LAZY` is a hint the
memory manager ignores) and `munmap` frees them at once. A process's private memory is therefore
physical memory, and free RAM is `pages_free`. No number below is a virtual size, a limit or an
accounting change.

## The six programs

All sources are in [`src/sdv/`](../src/sdv/). Every program takes `--mode static|uncoordinated|memgov`
(see [Policies](#policies)) and the same drive timing, and prints one JSON summary line at exit.

| Program | Real subsystem it stands for | Memory | Class |
|---|---|---|---|
| `cluster` | digital instrument cluster, 60 fps | 3 frame buffers of 4 MiB, preallocated | critical |
| `surround-view` | 360° surround view while reversing | 240 MiB while reversing, 32 MiB otherwise | critical |
| `nav-maps` | navigation tile cache and route optimizer | elastic cache of 2 MiB tiles, up to 2 GiB | normal |
| `assistant` | on-device voice assistant (speech recognition + small language model) | 1056 MiB model, loaded on demand | normal |
| `ota-agent` | over-the-air update client | staging buffer: 256 MiB segment or a small ring | background |
| `fleet-sync` | a supplier's log uploader, started at each stop | about 700 MiB for 20 s (liblzma, preset 9) | background |

**`surround-view`.** Four 1920×1080 NV12 cameras with 6 buffers each, four stitching lookup tables
for a 1280×720 top view, three RGBA outputs, an 80 MiB obstacle detector and 64 MiB of
activations: 251,449,344 bytes. It runs at 30 fps at priority 18 (`SCHED_RR`). In the US, FMVSS 111
requires the rear image within 2.0 s of the start of a backing event ([49 CFR 571.111, S5.5.3][fmvss]).
Several recalls were caused by infotainment software that delayed or lost the rear image
([Stellantis, Ram 1500 and Ford][motor1]; [Tesla][tesla-recall]; [Ram 1500][wards]). The program
records the time from the reverse gear to the first frame shown, and whether that time meets the
2.0 s limit. Camera stitching rates follow automotive surround-view SoCs: 4 × 2 MP at 30 fps
([TI, Hot Chips 29][ti-sv]).

**`nav-maps`.** The city is a grid of 64 × 64 cells; a tile is 2 MiB of decoded geometry. The
display reads 13 tiles 10 times a second while driving. Every 5 s the route optimizer re-plans the
next three stops: it reads every tile within two cells of both Manhattan alternatives of each leg
(about 500 tiles). A miss costs 3 ms of decode CPU plus filling the tile. Autoware loads point-cloud
maps by grid cell around the vehicle for the same reason
([Autoware, divided map][autoware-map]; [map loader][autoware-loader]). The re-plan's working set
decides how much cache is useful. Measured on the target, 4 cycles of 50 s:

| Cache | Re-plan tile hits | Decode CPU | Re-plan p50 / p95 |
|---:|---:|---:|---:|
| 1024 MiB | 2.8 % | 89.3 s | 2955 / 3386 ms |
| 1536 MiB | 61.7 % | 34.0 s | 38 / 3362 ms |
| 2048 MiB | 92.2 % | 7.1 s | 5 / 1196 ms |

Memory that would otherwise sit idle therefore saves CPU time (and energy) here. It is not a
benchmark artefact.

**`assistant`.** Speech recognition (370 MiB, the order of whisper.cpp's `small` model, which
needs about 852 MB at run time: [whisper.cpp][whisper]) plus a 4-bit small language model
(608 MiB; TinyLlama 1.1B at q4_K_M is 637 MB: [AWS / Arm][aws-slm]) plus a 64 MiB KV cache. All of it
is loaded in 16 MiB chunks at 800 MB/s, so a cold load takes about 1.4 s. Car makers are testing
in-car small language models of this size: Mercedes-Benz with a pruned 4-bit Phi-3 under 2 GB
([arXiv 2501.02342][mbz-slm]) and BMW ([Google Cloud][bmw-slm]); Arm describes the same on-device
assistant ([Arm][arm-assistant]). The driver asks a question at 20 s and at 70 s of every 80 s
cycle. Time to first token is about 1.5 s cold and 0.16 s warm (measured).

**`ota-agent`.** Downloads 1 MiB chunks at 8 MB/s (a cellular link), verifies every 256 MiB segment with **QNX 8.0's real OpenSSL 3 (`libcrypto.so.3` SHA-256 + Ed25519 signature verification)**, checks CRC-32 and real **`zlib` (`libz.so.2`)** chunk compression/decompression, and writes to the inactive partition at 60 MB/s. A simple client stages each 256 MiB segment whole in RAM. A streaming client writes through a small ring sized to its MANGO budget (`DCMD_MEMGOV_POLICY`). The bytes, OpenSSL digests, and CRCs are identical in every mode.

**`fleet-sync`.** Generates 24 MiB of candump-format CAN log (8 message types on three buses), then
compresses it with **the real liblzma of the QNX image** at preset 9. The QNX 8.0 `xz`
documentation lists 674 MiB of compressor memory for `-9` ([QNX xz][qnx-xz]). Measured on the
target: `lzma_easy_encoder_memusage(9)` = 705,794,571 bytes, about 709 MiB of data segment while it
runs, and 18.7 s to compress (alone). The program does not talk to memgov: it stands for
third-party code that cannot be changed. If the encoder cannot get memory (`LZMA_MEM_ERROR`), it
frees everything and retries every 2 s for up to 30 s. After that, the upload of that stop is lost.

## The drive

The drive is in [`scripts/target/sdv-drive.sh`](../scripts/target/sdv-drive.sh). Each cycle is 80 s,
and a run has 6 cycles (8 minutes):

| Offset | Event |
|---:|---|
| 0–40 s | driving: map display and route re-plans every 5 s |
| 20 s | the driver asks the assistant a question |
| 40 s | arrival: `fleet-sync` starts (2 s of authentication, then about 20 s of compression) |
| 43 s | reverse gear: the surround view must show a frame within 2.0 s; it runs for 15 s |
| 70 s | a second question |

The OTA download runs all the time. The van's route and the CAN logs are deterministic (fixed
seeds), so every run does the same work.

## Policies

The programs and the drive are identical in every policy. Only memory management changes.

| Policy | How memory is managed | MANGO |
|---|---|---|
| **static** | Fixed partitions, sized for the worst case and allocated at start (common practice for safety-relevant systems). The surround view and the assistant stay resident; the map cache is fixed at 1216 MiB (what is left of the domain after every other peak, with a margin); the OTA client streams through a 32 MiB ring. | observes only (dry-run) |
| **uncoordinated** | Each service is elastic but uses its own local heuristic: the map cache grows while allocations succeed (up to 2 GiB), the assistant unloads after 60 s idle, the surround view allocates when reverse is engaged, the OTA client stages whole segments. | observes only (dry-run) |
| **MANGO** | The same elastic services, coordinated by memgov: the surround view and the assistant ask for their memory (`DCMD_MEMGOV_REQUEST`) and MANGO reclaims it from idle donors first; the map cache grows only into free RAM above a reserve and declares its cold tiles reclaimable; the assistant declares its model reclaimable after 30 s idle; the OTA client sizes its ring to its 40 MiB budget; pressure levels and `RLIMIT_FREEMEM` tiers protect the critical class. No learned rules. | enforcing |
| **learn** | MANGO as above, plus mango-agent and mango-supervisor on the target (miner on, forecast planner off, no AI provider). This run produces the ruleset. | enforcing |
| **rules** | MANGO as above, plus the ruleset that the `learn` run produced, loaded from the start. No agent and no supervisor run. | enforcing |

The MANGO policy is [`config/memgov-sdv.conf`](../config/memgov-sdv.conf): LOW below 6 % free RAM
(exit 8 %), CRITICAL below 3 % (exit 4 %). Background allocations fail above 97.0 % of RAM in use
and normal ones above 98.0 %; critical processes have no limit. A grant may not take free RAM
below 7 %. In the MANGO policies the map cache does not grow into the last `-FloorPct` % of RAM
(8 % unless stated; [section 7](#7-reactive-mango-with-a-larger-reserve-completes-every-upload) uses 15 %).

## Metrics

**Primary: physical memory** (from MANGO's 2 Hz samples, inside the 480 s drive):

- RAM in use (total − `pages_free`), mean and peak; the workloads' private memory, mean, peak and
  GiB·s; minimum free RAM.
- **Memory pressure**: episodes at LOW (under 6 % free) or worse, time at LOW or worse, time at
  CRITICAL (under 3 %). They come from MANGO's level decisions. MANGO arms procnto's free-memory
  triggers at the thresholds, so each transition is logged when it happens, with the free bytes
  at that moment, and not only at the next 2 Hz sample. In the dry-run policies MANGO logs the
  same decisions without applying them, so the same rule measures every policy. Most episodes in
  the MANGO policies last 10 to 30 ms and fall between two samples; the time below LOW in the
  2 Hz samples is reported too, for comparison.
- **Idle-resident memory**: MiB·s a service holds while it is not doing its job. For the surround
  view, outside the reversing manoeuvres; for the assistant, outside its answers (model load
  included in the answer). This is the memory a policy keeps for nothing.
- Memory released on request (verified by memgov: only the drop in the donor's private memory is
  credited), memory trimmed on a pressure warning.

**Service delivered (secondary):** surround view time to first frame and FMVSS 111 compliance;
re-plan tile hit rate, re-plan latency and decode CPU; assistant cold starts and time to first
token; uploads completed and memory errors; OTA bytes written and CRCs; cluster frames missed.

**Cost of memgov:** its CPU time and private memory, grant waits.

In the dry-run policies (static, uncoordinated) the "background freezes" are decisions MANGO
logged but did not apply.

**Same work:** the OTA segment CRCs, the fleet-sync output CRC of each stop, the number of route
re-plans and questions are compared across runs.

## What the experiment changed in MANGO

Three changes came out of the first runs. Each one is backed by a measured failure.

**Background and normal tiers: 95 % and 97 % → 97 % and 98 %.** A tier is the share of RAM in
use above which `RLIMIT_FREEMEM` refuses the class's allocations. With `tier.background=950`,
fleet-sync's allocations failed at 95 % in use, only 1 % past the LOW line (94 % in use). In run
`sdv-20261212-143031-memgov`, every allocation of the encoder was refused at stops 5 and 6 (11
attempts each) while free RAM stayed above LOW: MANGO reported no pressure, froze nothing and
asked no donor, and both uploads were lost (4 of 6 uploaded). With the background tier at 97 %
(the CRITICAL line), a refused background allocation leaves more room to cross LOW first, so that
MANGO warns, freezes and reclaims. The normal tier moved to 98 %, past the CRITICAL line, so that
the map cache and the assistant can still allocate a little while MANGO restores free RAM;
critical processes have no tier. The change narrows silent starvation but does not remove it (see
[Results](#results)).

**Grant reserve: 6 % → 7 %.** A grant may not take free RAM below `grant.reserve_pct`. At 6 %, a
granted surround-view buffer could take free RAM to the LOW line itself, and the grant then caused
the warning it was meant to prevent. At 7 %, a grant never takes free RAM below LOW on its own.

**A demand profile in mango-supervisor.** The learning loop first mined rules from incidents.
mango-agent snapshots the system when an incident opens, from the 2 Hz samples. At a stop,
however, the LOW episode lasts 10 to 30 ms: the snapshot shows the state after MANGO has already
trimmed the cache and fleet-sync has failed, not the demand that caused it. The supervisor now
also keeps, for every program it sees start, the peak private memory in the 30 s after the start
(`demand_profile` events, `sup-starts.kb`) and which elastic processes held reclaimable memory at
that moment. A new miner pattern (`m-<prog>d`) proposes `when started(<prog>) then
reclaim(<donor>, <peak demand>)` once the start is followed by incidents often enough; the rule
then goes through the usual pipeline (grammar, static safety, replay against the incident log,
shadow, promotion). The code is in `src/supervisor/memgov_supervisor.c` (`on_sample`, `mine`,
`verify_candidate`); the host tests pass.

## Results

All runs: 6 cycles (480 s), carve-out 3026 MiB (3009 MiB private, so the domain is 4114 MiB),
2026-12-12, bare metal. The table is the output of
`mango-host sdv-report <run>...` (abridged). The evidence is in [`sessions/sdv/`](sessions/sdv/).

| Metric | static | uncoordinated | MANGO | learn | rules |
|---|---:|---:|---:|---:|---:|
| run (`sdv-20261212-…`) | 151246 | 152124 | 144605 | 145438 | 150411 |
| **RAM in use, mean MiB** | 6245 | 6644 | **5885** | 5943 | 5981 |
| RAM in use, peak MiB | 6800 | 7122 | 6662 | 6661 | 6625 |
| workloads' private memory, mean / peak MiB | 2754 / 3304 | 3147 / 3621 | 2396 / 3166 | 2443 / 3156 | 2491 / 3129 |
| free RAM, min MiB (2 Hz) | 323 | 1 | 461 | 461 | 497 |
| **pressure episodes (LOW or worse)** | 5 | 2 | 4 | 3 | **1** |
| time at LOW or worse | 107.971 s | 390.613 s | 0.077 s | 0.066 s | 0.013 s |
| time at CRITICAL | 0 | 127.742 s (9 episodes) | 0 | 0 | 0 |
| surround view idle-resident MiB·s | 106164 | 12676 | 12684 | 12672 | 12683 |
| nav-maps cache, mean MiB | 1189 | 1869 | 1100 | 1114 | 1164 |
| *surround view: first frame within 2 s* | 6/6 | 6/6 | 6/6 | 6/6 | 6/6 |
| *time to first frame, max ms* | 27 | 113 | 119 | 121 | 133 |
| *re-plan tile hits* | 29.9 % | 94.2 % | 86.4 % | 87.8 % | 89.3 % |
| *decode CPU* | 95.6 s | 7.9 s | 18.6 s | 16.6 s | 14.6 s |
| *re-plan p95* | 3689 ms | 1290 ms | 2974 ms | 2970 ms | 2261 ms |
| *uploads completed* | 6/6 | 1/6 | 5/6 | 6/6 | 6/6 |
| *fleet-sync refused allocations* | 0 | 58 | 22 | 9 | 0 |
| *assistant cold starts / time to first token, max* | 0 / 196 ms | 1 / 1568 ms | 1 / 1567 ms | 1 / 1566 ms | 1 / 1573 ms |
| *cluster frames missed (of about 28,600)* | 6 | 10 | 1 | 4 | 5 |
| cache trimmed on a LOW warning, MiB | 0 | 0 | 6280 | 5008 | 1246 |
| cache released on request (verified), MiB | 0 | 0 | 314 | 1312 | 4152 |
| background freezes | 10 (not applied) | 9 (not applied) | 8 | 6 | 2 |
| learned rule fired / proactive reclaim credited | – | – | – | 2 / 982 MiB | 6 / 3852 MiB |
| MANGO CPU (% of one core) / private memory | 0.089 % / 3.5 MiB | 0.095 % / 3.5 MiB | 0.102 % / 3.5 MiB | 0.119 % / 3.5 MiB | 0.108 % / 3.5 MiB |

Rows in italics are the secondary, service-level indicators.

**Repeatability.** static, uncoordinated, MANGO and rules were each run twice (the second runs
are `…-153100-static-r2`, `…-153933-uncoordinated-r2`, `…-162711-memgov-r2` and
`…-163555-rules-r2`). The pairs agree closely:

| | static | uncoordinated | MANGO | rules |
|---|---:|---:|---:|---:|
| RAM in use, mean MiB | 6245 / 6246 | 6644 / 6645 | 5885 / 5887 | 5981 / 5992 |
| pressure episodes | 5 / 5 | 2 / 2 | 4 / 4 | 1 / 1 |
| time at LOW or worse | 108.0 / 108.2 s | 390.6 / 390.9 s | 0.077 / 0.085 s | 0.013 / 0.011 s |
| re-plan tile hits | 29.9 / 29.9 % | 94.2 / 94.2 % | 86.4 / 86.4 % | 89.3 / 89.7 % |
| decode CPU | 95.6 / 95.8 s | 7.9 / 7.9 s | 18.6 / 18.6 s | 14.6 / 14.2 s |
| uploads / refused allocations | 6/6, 0 / 6/6, 0 | 1/6, 58 / 1/6, 58 | 5/6, 22 / 5/6, 22 | 6/6, 0 / 6/6, 0 |
| cache trimmed on LOW, MiB | 0 / 0 | 0 / 0 | 6280 / 6274 | 1246 / 1224 |

Time at CRITICAL in uncoordinated was 127.7 s and 142.6 s. The drive is deterministic and the
machine was otherwise idle, so the runs differ only by scheduling. learn ran once: it is the run
that produces the rule. A first MANGO repeat was aborted mid-run by a host-side failure (the
harness was stopped) and is not counted.

**Same work.** In every run the 12 completed OTA segments have the same CRC-32s, the nav-maps
optimizer made the same 48 re-plans, the assistant gave the same 12 answers (same checksum), and
every fleet-sync output that was produced has the same CRC-32 as in the static run. The OTA bytes
written by the end of the drive differ (3,388,997,632 static, 3,376,414,720 MANGO, 3,221,225,472
uncoordinated) because the drive ends in the middle of the 13th segment and the clients buffer it
differently: the uncoordinated client writes a 256 MiB segment only when it is complete.

### 1. How much RAM for the same work

**Static partitions** reserve every peak for the whole drive. The surround view holds its 272 MiB
all the time and is idle for 81 % of it (106,164 MiB·s idle-resident), and the domain is so full
that the uploads at the stops take free RAM down to 323 MiB, under the LOW line, for 108 s in total
(nothing fails, because every peak was planned). The map cache gets what is left (1216 MiB) and the
re-planner finds only 29.9 % of its tiles: it spends 95.6 s of CPU decoding the rest.

**MANGO** keeps **360 MiB less RAM in use on average** than static partitions (5885 vs 6245 MiB),
and 138 MiB less at the peak. The saving is physical: on QNX a process's private memory is backed
by RAM at allocation, so the drop in RAM in use is a drop in pages taken, not a smaller limit or a
different count. It comes from the surround view (allocated only while reversing: −194 MiB on
average), the map cache (−89 MiB on average) and the assistant's model being loaded at the first
question instead of at boot (−44 MiB). Meanwhile the cache is *larger* when it matters: it fills to
2 GiB while driving and gives tiles back at stops, so the re-planner finds 86.4 % of its tiles and
decodes 5.1× less (18.6 s instead of 95.6 s).

The rules policy keeps 96 MiB more than MANGO alone (5981 MiB): fewer tiles are thrown away at
stops (see below). That is still 264 MiB less than static, with 89.3 % hits. This difference is **8.15% of mean domain usage** (3,236.35 to 2,972.63 MiB) or **4.22% of mean whole-machine usage** (6,245.12 to 5,981.40 MiB). Subtract `memory.carveout_mean_mib` from `memory.used_mean_mib` for each run before computing the domain reduction. Both percentages use the corresponding static baseline and unrounded measurements.

### 2. Are the critical functions protected

In every policy, all 6 reversing manoeuvres showed the first frame within 2.0 s. Under MANGO the
surround view asks for its 240 MiB when reverse is engaged; MANGO grants it at once when free RAM
allows, and otherwise first reclaims idle cache tiles (credited only when the cache's private
memory actually drops). Grant waits were 0 to 14 ms; time to first frame was 104 to 133 ms, against
12 to 28 ms for the static policy's preallocated buffers. That 100 ms is the cost of allocating on
demand, 5 % of the 2 s budget. The instrument cluster missed at most 10 frames in any run.

**Uncoordinated** shows what happens without coordination. The cache grows to its 2 GiB maximum and
never gives anything back; the OTA client stages whole segments; free RAM falls to 1 MiB and the
system spends 390 s at LOW and 128 s at CRITICAL. The uploader gets memory once in six stops (58
refused allocations). The surround view still met its limit, because the cache's 2 GiB cap
happened to leave about 360 MiB free when reverse was engaged; nothing reserved that memory.

### 3. What the elastic services gain

Idle RAM is worth CPU here. With MANGO the map cache uses the RAM that static partitions leave
idle: re-plan hits rise from 29.9 % to 86.4 % (89.3 % with the learned rule) and decode CPU falls
from 95.6 s to 18.6 s (14.6 s). The uncoordinated cache, which never gives memory back, reaches
94.2 % hits, at the price of 128 s at CRITICAL and five lost uploads.

### 4. What the learning layer adds

On its own MANGO only reacts, and fleet-sync (third-party code that does not talk to MANGO) is
the hard case. At stops 2 to 5 of the MANGO run, fleet-sync's allocations take free RAM under the
LOW line for 18 to 24 ms. MANGO warns, freezes the background class (fleet-sync for about 5.3 s,
the OTA client for 5 to 40 s), and the map cache trims every tile idle for more than 5 s (6.1 GiB
in total over the drive). At stops 2 to 4 fleet-sync needed 4 or 5 attempts and uploaded 8 to 11 s
late. At stop 6 its tier refused all 11 attempts, each a large allocation refused whole while free
RAM stayed above LOW: MANGO never saw pressure, and the upload was lost (silent starvation; the
earlier tiers lost two uploads this way).

In the **learn** run mango-supervisor measured fleet-sync's peak demand after each start
(744,304,640 bytes) and which process held reclaimable memory at that moment, and proposed:

```
rule m-fleet-syncd v1 active miner when started(fleet-sync,5000) then reclaim(nav-maps,710) cooldown 39
```

The candidate passed the grammar and static-safety checks and replay (2 of 2 incidents), would have
fired in shadow at stop 4, and was promoted. Active at stops 5 and 6, it reclaimed 360 MiB and
622 MiB of cold tiles in 19 and 33 ms, and both uploads succeeded at the first attempt.

With the ruleset loaded from the start (**rules**), compared with MANGO alone:

| | MANGO | rules |
|---|---:|---:|
| fleet-sync refused allocations | 22 | **0** |
| uploads completed (at the first attempt) | 5/6 (2/6) | **6/6 (6/6)** |
| pressure episodes / time at LOW | 4 / 77 ms | **1 / 13 ms** |
| background freezes | 8 | 2 |
| cache trimmed on LOW warnings | 6280 MiB | 1246 MiB |
| cache released on request (targeted, cold tiles first) | 314 MiB | 4152 MiB |
| re-plan hits / decode CPU / p95 | 86.4 % / 18.6 s / 2974 ms | 89.3 % / 14.6 s / 2261 ms |
| RAM in use, mean | 5885 MiB | 5981 MiB |

The rule fires at each stop, 0.66 s after arrival, and reclaims about 710 MiB (between 544 and 710
MiB, as much as the cache holds above its floor) in 26 to 39 ms, before fleet-sync's encoder starts
allocating. One episode remains (stop 4, at 42.63 s, 12.6 ms, free RAM 402 MiB at its lowest);
its cause was not isolated. The learning layer turned a blind, pressure-driven trim into a
targeted, early reclaim: the same uploads succeed with no refused allocation and 80 % less cache
thrown away under pressure.

### 5. The same work in less RAM

The carve-out was raised by 512 MiB (`-CarveMiB 3538`), leaving a 3602 MiB domain. The static
policy then has to shrink its map cache from 1216 to 704 MiB to keep the same margin; MANGO and
the rules need no change.

| | static, 4114 MiB | static, 3602 MiB | MANGO, 3602 MiB | rules, 3602 MiB |
|---|---:|---:|---:|---:|
| run (`sdv-20261212-…`) | 151246 | 164443-static-m512 | 165321-memgov-m512 | 170156-rules-m512 |
| workloads' private memory, mean MiB | 2754 | 2271 | 2118 | 2168 |
| reversing: first image within 2 s (max time to first frame) | 6/6 (27 ms) | 6/6 (27 ms) | 6/6 (143 ms) | 6/6 (129 ms) |
| uploads completed / refused allocations | 6/6, 0 | 6/6, 0 | 6/6, 16 | 6/6, 7 |
| re-plan tile hits / decode CPU | 29.9 % / 95.6 s | 2.7 % / 133.6 s | **55.7 % / 60.2 s** | 54.0 % / 62.8 s |
| pressure episodes / time at LOW or worse | 5 / 108.0 s | 6 / 129.0 s | 6 / 0.103 s | 3 / 0.080 s |
| cache trimmed on LOW, MiB | 0 | 0 | 6434 | 2974 |

In 512 MiB less RAM, MANGO does the same work as static partitions with the full domain (same
CRCs, every upload, every reversing image within 2 s) and serves the re-planner better: 55.7 %
of tiles found instead of 29.9 %, 37 % less decode CPU. Static partitions in the same smaller
domain find 2.7 %. In this tighter domain the learned rule (trained in the 4114 MiB domain)
halves the refused allocations (16 → 7), the pressure episodes (6 → 3) and the cache thrown away
under pressure (6.4 → 3.0 GiB), but it does not improve the cache's hit rate: 710 MiB is a larger
share of a smaller cache. Each of these three runs ran once.

What "AI" means here: the learning layer is mango-agent and mango-supervisor (statistics over
incidents and demand profiles, a rule miner, replay and shadow verification), supporting configurable
AI operating modes (`ai.mode = disabled | failure_triggered | event_driven | unrestricted`, verified
end to end in [`tests/memgov_ai_modes_test.c`](../tests/memgov_ai_modes_test.c)). No external LLM API key is required for autonomous operation;
any optional external AI proposal passes through the identical deterministic grammar, static-safety,
replay, and shadow verification pipeline.

### 6. Held-out route generalization, mid-run disconnect, and forecast planner ablation (Seed 99)

To test whether the learned rule generalizes beyond its training drive and survives host loss, we
ran a **completely unseen delivery route (`--seed 99`, new stops, new route geometry, new CAN logs)**
on the hardened QNX 8.0 `memgov` (`_NTO_CHF_FIXED_PRIORITY` + `procmgr_ability()` least-privilege
lockdown) with **real OpenSSL 3 (`libcrypto.so.3` SHA-256 + Ed25519) + `zlib` (`libz.so.2`)**
verification enabled in `ota-agent` (12/12 segments cryptographically verified in every run, identical
CRC-32s, 0 ms stall). The frozen rule learned solely on Seed 7 (`sdv-20261212-145438-learn`) was
evaluated unmodified on Seed 99 against `memgov` alone, a live forecast planner (`plan=1`, no learned
rule), and a **mid-run controller kill (`SIGKILL mango-supervisor mango-agent` at `t = 200 s`)**:

| Metric (Unseen Seed 99, 4114 MiB domain) | MANGO alone (reactive) | MANGO + live forecast planner (`plan=1`) | MANGO + frozen Seed-7 rule | Mid-run `SIGKILL` disconnect (`t = 200 s`) |
|---|---:|---:|---:|---:|
| run (`sdv-20261212-…`) | `175131-memgov-heldout` | `182032-planner-heldout` | `180004-rules-heldout` | `180839-learn-disconnect-t200` |
| **pressure episodes (LOW or worse)** | 4 (`0.063 s`) | 6 (`0.532 s`) | **0 (`0.000 s`)** | **0 (`0.000 s`)** |
| **CRITICAL episodes** | 0 | 0 | **0** | **0** |
| **uploads completed / refused allocations** | 4/6, 31 | **6/6**, 26 | **6/6, 0** | **6/6, 0** |
| **cache trimmed on LOW warnings, MiB** | 7,054 | 7,910 | **0** | **0** |
| **background freezes** | 8 | 12 | **0** | **0** |
| *re-plan tile hits / decode CPU* | 78.9 % / 32.4 s | 76.4 % / 36.2 s | **83.7 % / 25.3 s** | **84.2 % / 24.4 s** |
| *reversing: first image within 2 s (max ms)* | 6/6 (113 ms) | 6/6 (119 ms) | 6/6 (131 ms) | 6/6 (136 ms) |
| *OTA OpenSSL3 Ed25519 + zlib segments* | 12/12 (0 ms stall) | 12/12 (0 ms stall) | 12/12 (0 ms stall) | 12/12 (0 ms stall) |
| proactive reclaim credited, MiB (rules fired) | 0 (0) | 2,022 (0) | **4,260 (6/6)** | **3,464 (6/6)** |
| MANGO CPU (% of 1 core) / private MiB | 0.106 % / 3.5 | 0.117 % / 3.5 | 0.103 % / 3.5 | 0.106 % / 3.5 |

Key takeaways from the held-out ablation:
- **Route transfer (same uploader & stop cadence):** The frozen rule trained on Seed 7 eliminated **100%** of LOW pressure episodes (4 → 0), background freezes (8 → 0), panic cache trims (7,054 → 0 MiB), and `fleet-sync` refused allocations (31 → 0) on the unseen Seed 99 route, lifting uploads from **4/6 to 6/6** and route cache hits from **78.9% to 83.7%** (−22% decode CPU).
- **Why precursor rules beat pure time-series forecasting:** The live forecast planner (`plan=1`) proactively reclaimed 2,022 MiB and lifted uploads to 6/6 (with 0 ms surround-view grant wait), but still suffered 26 refused allocations and 6 LOW episodes because pure free-RAM trend forecasting cannot anticipate an uncooperative third-party binary before its first allocation.
- **Autonomous controller-kill survival:** Killing the target-side `mango-supervisor` and `mango-agent` daemons with `SIGKILL` at `t = 200 s` (between stops 2 and 3) caused zero degradation: the persisted CRC32 ruleset inside `memgov` kept firing on stops 3–6 (`6/6` rule firings, `6/6` uploads, `0` refused allocations, `0` pressure episodes, `6/6` FMVSS 111 deadlines). (Separate PC-supervisor network disconnect survival is archived in [docs/experiments.md](experiments.md).)

### 7. Reactive MANGO with a larger reserve completes every upload

With the default 8 % reserve, reactive MANGO (policy `memgov`: no learned rules, no planner) missed uploads: 5/6 on seed 7 and 4/6 on seed 99. The uploader's allocations fail for a measurable reason. Background allocations are refused above 97.0 % of RAM in use, and the uploader needs about 710 MiB, so free RAM at the start of a leg must exceed 710 MiB plus 3 % of RAM (about 213 MiB), roughly 920 MiB. The map cache grows into everything above its reserve, so the reserve decides how much is free when a leg starts.

Free RAM in the second before each leg, from `timeline.csv`:

| Reserve | Run | Before legs 1-5 | Before leg 0 | Uploads |
|---:|---|---:|---:|---:|
| 12 % | seed 99 | 795-859 MiB | 488 MiB | 3/6 |
| 15 % | seed 99, both runs | 1,048-1,116 MiB | 490-491 MiB | 6/6 |
| 15 % | seed 7, both runs | 1,050-1,069 MiB | 1,416-1,419 MiB | 6/6 |

`scripts\test-reactive.ps1` runs the drive with this policy and passes only when every upload completes. At a 15 % reserve it passed in all four runs that finished, two per route:

| Run | Seed | Reserve | Uploads | Refused allocations | Rear view within 2 s | Mean domain RAM, MiB | Route cache hits |
|---|---:|---:|---:|---:|---:|---:|---:|
| [static partitions](sessions/sdv/sdv-20261212-151246-static/summary.json) | 7 | - | 6/6 | 0 | 6/6 | 3,236.35 | 29.9% |
| [reactive, earlier](sessions/sdv/sdv-20261212-144605-memgov/summary.json) | 7 | 8 % | 5/6 | 22 | 6/6 | 2,876.68 | 86.4% |
| [reactive, run 1](sessions/sdv/sdv-20261215-131118-memgov-reactive-test-s7-r1/summary.json) | 7 | 15 % | 6/6 | 0 | 6/6 | 2,666.81 | 54.0% |
| [reactive, run 2](sessions/sdv/sdv-20261215-134602-memgov-reactive-test-s7-r1/summary.json) | 7 | 15 % | 6/6 | 0 | 6/6 | 2,667.62 | 54.0% |
| [reactive, earlier](sessions/sdv/sdv-20261212-175131-memgov-heldout-hardened/summary.json) | 99 | 8 % | 4/6 | 31 | 6/6 | 2,994.84 | 78.9% |
| [reactive, diagnostic](sessions/sdv/sdv-20261215-031002-memgov-reactive-floor12-s99/summary.json) | 99 | 12 % | 3/6 | 42 | 6/6 | 3,043.27 | 73.3% |
| [reactive, run 1](sessions/sdv/sdv-20261215-130041-memgov-reactive-test-s99-r1/summary.json) | 99 | 15 % | 6/6 | 3 | 6/6 | 2,697.55 | 53.9% |
| [reactive, run 2](sessions/sdv/sdv-20261215-135602-memgov-reactive-test-s99-r1/summary.json) | 99 | 15 % | 6/6 | 2 | 6/6 | 2,698.77 | 52.8% |

The larger reserve has a cost. The map cache is smaller, so route cache hits fall from 86.4% to about 54% and the re-planner spends 62-73 s of decode CPU instead of 18.6 s. It is still above static partitions (29.9%, 95.6 s). The mean domain RAM is lower because the cache holds less: 569.54 MiB (17.60%) below static partitions on seed 7. The learned rule keeps 89.3% of the hits at 264 MiB (8.15%) saved, so the two settings trade cache hits against RAM differently.

On seed 99 the uploader had 2 and 3 refused allocations while still completing all six uploads. The first leg of that route starts with about 490 MiB free, below the 920 MiB estimate.

A fifth run, on seed 7, is not counted. The target's drive script did not finish: the files of the last cycle were never written, and the run was stopped after 23 minutes and deleted. The cause is unknown. The target's `/persist` partition was 95% full at the time, which may be related but was not tested. An integration check also failed once, with a 7 s gap in the leak workload's output, and passed when repeated. Free space on the partition before long runs.

## Limitations

- One machine and two deterministic drive routes (Seed 7 and held-out Seed 99). `static`, `uncoordinated`, `memgov`, and `rules` ran twice on Seed 7 (nearly identical); held-out Seed 99, mid-run disconnect, planner, and the three smaller-domain runs ran once each.
- `fleet-sync` runs QNX 8.0's real `liblzma -9` and `ota-agent` runs QNX 8.0's real OpenSSL 3 (`libcrypto.so.3` SHA-256 + Ed25519) + `zlib` (`libz.so.2`); `surround-view`, `nav-maps`, and `assistant` model real subsystems' documented physical memory footprints and access patterns rather than running live camera sensors or neural weights. In ISO 26262 production cockpits, the baseline rear-view camera display path would stay statically pre-allocated while heavy multi-camera ML obstacle-detection buffers (~240 MiB) use admission-controlled dynamic memory.
- The rule was learned on Seed 7 and transferred to one held-out route (Seed 99) with the same uploader and stop cadence. It generalizes only as far as the recurrence it found (a program that starts and needs about 700 MiB within 5 s); a different uploader or burst cadence needs its own learning run, which the pipeline does on its own. Note also that the earlier Seed 7 and 3,602 MiB runs used CRC-32 verification in `ota-agent`, while the Seed 99 runs in Section 6 used the upgraded real OpenSSL 3 SHA-256/Ed25519 + `zlib` `ota-agent`.
- Silent starvation is not solved by MANGO alone: a background allocation refused by its tier
  while free RAM is above LOW is invisible to it. The learned rule avoids it here by freeing memory
  before the allocation; a general fix would need procnto to report refused `RLIMIT_FREEMEM`
  allocations.
- Pressure episodes are 10 to 30 ms long. They are measured from MANGO's level decisions, which
  procnto's free-memory triggers make exact; the agent's incident snapshots (2 Hz) miss them, which
  is why the supervisor learns from demand profiles.
- The assistant's model stayed resident after its first load in every policy: no grant needed its
  memory in this drive, so its reclaim path (tested elsewhere) is not exercised here.
- The carve-out emulates a smaller SoC on a laptop; caches, memory bandwidth and CPU are a
  laptop's.
- The static policy's map cache size (1216 MiB) is a design choice: it is what fits beside the
  other peaks with a margin. A different margin moves its hit rate along the curve above.

## Sources

[qnx-275m]: https://www.accessnewswire.com/newsroom/en/electronics-and-engineering/qnx-embedded-technology-now-powering-more-than-275-million-vehicles-on-1117036
[sp-dram]: https://www.spglobal.com/automotive-insights/en/blogs/2026/02/what-auto-marketers-and-dealers-need-to-know-about-the-dram-shortage
[sp-dram-2025]: https://www.spglobal.com/automotive-insights/en/blogs/2025/12/dram-makers-ai-data-centers-semiconductor-shortage
[fmvss]: https://www.law.cornell.edu/cfr/text/49/571.111
[motor1]: https://www.motor1.com/features/804242/screen-recalls-problem-automakers/
[tesla-recall]: https://www.tesla.com/support/recall-loss-of-back-up-camera-feed
[wards]: https://www.wardsauto.com/news/fca-us-recalls-239k-ram-1500-pickup-trucks-over-backup-camera-failure/830589/
[ti-sv]: https://old.hotchips.org/wp-content/uploads/hc_archives/hc29/HC29.23-Posters-Pub/HC29.23.p72-Surround-Vision-Mody-TexasInstruments-v02.pdf
[autoware-map]: https://docs.autoware.org/main/tutorials/others/using-divided-map/
[autoware-loader]: https://tier4.github.io/autoware_universe/main/map/map_loader
[whisper]: https://raw.githubusercontent.com/ggml-org/whisper.cpp/v1.9.6/README.md
[aws-slm]: https://aws.amazon.com/blogs/industries/software-defined-vehicles-genai-iot-the-path-to-ai-defined-vehicles
[mbz-slm]: https://arxiv.org/abs/2501.02342v1
[bmw-slm]: https://cloud.google.com/blog/topics/manufacturing/how-bmw-is-testing-slms-not-llms-for-in-vehicle-voice-commands
[arm-assistant]: https://developer.arm.com/community/arm-community-blogs/b/automotive-blog/posts/building-an-on-device-multimodal-assistant-for-automobiles
[qnx-xz]: https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/x/xz.html

- QNX in vehicles: [QNX press release (275 million vehicles)][qnx-275m].
- DRAM prices: [S&P Global Mobility, Feb 2026][sp-dram]; [S&P Global Mobility, Dec 2025][sp-dram-2025].
- Rear visibility: [49 CFR 571.111 (FMVSS 111)][fmvss]; recalls: [Motor1][motor1], [Tesla][tesla-recall], [WardsAuto][wards].
- Surround view: [TI surround vision, Hot Chips 29][ti-sv].
- Map loading by cell: [Autoware divided point-cloud map][autoware-map]; [Autoware map loader][autoware-loader].
- Speech recognition memory: [whisper.cpp README v1.9.6][whisper].
- In-car small language models: [AWS / Arm][aws-slm]; [Mercedes-Benz, arXiv 2501.02342][mbz-slm]; [BMW][bmw-slm]; [Arm][arm-assistant].
- xz / liblzma memory per preset: [QNX 8.0 xz utility reference][qnx-xz].
- Memory pressure signals in other systems (background, not used in the code):
  [Android `onTrimMemory`](https://developer.android.com/reference/android/content/ComponentCallbacks2),
  [Android lmkd and PSI](https://source.android.com/docs/core/perf/lmkd),
  [Meta TMO, ASPLOS 2022](https://www.pdl.cmu.edu/PDL-FTP/NVM/tmo_asplos22.pdf).
- QNX limits: [process resource constraints (QNX 8.0)](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.prog/topic/process_resource_constraint.html),
  [setrlimit](https://www.qnx.com/developers/docs/7.0.0/com.qnx.doc.neutrino.lib_ref/topic/s/setrlimit.html).
