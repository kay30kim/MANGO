# Demo video script (2:41)

1920×1080, 30 fps, 2:41 (161.4 s), under the 3-minute limit. Two presenters: Nicolas (Valparaíso) explains, Kay (Vancouver) calls, demonstrates and closes. The video is built in Remotion in a local workspace that is not part of this repository.

**Style.** One light ground taken from the MANGO logo ([mark](img/mango-mark.svg)). Orange is MANGO and what it does; red is failure only; everything else is ink or grey. The voice explains and the picture shows: no slide titles, corner tags or footnotes; one caption style for the whole video. The demo scene replays the recorded bare-metal runs from their data files.

## Script

Times are from the current cut with temporary synthetic voices; they shift slightly when the real voices are recorded.

| Time | Who | Line | On screen |
|---|---|---|---|
| 0:00–0:14.6 | news | *Elon Musk:* "And I'd say my biggest concern actually is memory." *Sundar Pichai:* "We are constrained in those things in the short term." *Sam Altman:* "…the world's limited supply of DRAM…" *Michael Dell:* "But the demand is growing faster than the supply." *Jensen Huang:* "We are supply constrained." *Elon Musk:* "That's why you see your DDR prices going ballistic." | Six short news clips, name and caption on each. |
| 0:17.2 | Kay | Hey Nicolas, have you seen the news? There's a RAM shortage! | A map of the Americas. Kay calls from Vancouver; the line reaches Valparaíso. |
| 0:21.1 | Nicolas | Yeah, I know. But what if we're not short on RAM... just wasting it? | A ring pulses on whoever speaks. |
| 0:24.9 | Kay | What do you mean? | |
| 0:26.8 | Nicolas | Look inside a car's computer. The cluster, navigation, media and software updates each get a fixed slice of RAM, sized for the worst case. | One RAM bar split into four fixed slices. |
| 0:36.3 | Nicolas | So memory sits idle in one slice, while the update next door runs out. | Most slices sit idle (hatched); the update grows into its wall and overflows in red: out of memory. |
| 0:42.1 | Nicolas | That's why we built MANGO. It lends idle RAM to the apps that can use it, and takes it back before a critical app needs it. | The logo builds. The walls go: one shared pool. Memory is lent to the update in orange, then taken back when the cluster grows. |
| 0:50.4 | Nicolas | MANGO is a native QNX resource manager, with no kernel changes. It sets limits with prlimit, so QNX itself refuses allocations beyond them. | Three layers: applications, MANGO (`/dev/memgov`), QNX microkernel (`procnto`). `prlimit()` sets caps on the apps; an allocation goes straight to `procnto`, not through MANGO, and is refused. |
| 1:01.1 | Nicolas | When the driver shifts into reverse, the camera asks for memory first. MANGO holds the reply, tells navigation to release map tiles, measures what was freed, and only then says yes. | Message sequence between rear camera, MANGO and navigation: `devctl(DCMD_MEMGOV_REQUEST)` for 240 MiB, reply held, `MsgDeliverEvent`, map tiles released with `munmap()`, `devctl(DCMD_MEMGOV_RECLAIM_ACK)`, freed memory measured, `MsgReply`. |
| 1:14.6 | Nicolas | On a host PC, MANGO Studio forecasts demand every five seconds and solves a mixed-integer program with HiGHS. | Host PC and QNX target: telemetry up, a forecast band, the policy sent down. |
| 1:22.5 | Nicolas | In one recorded cycle: 24,640 possible policies. HiGHS proved its plan within half a percent of optimal, in 364 milliseconds. | Exactly 24,640 dots, narrowed down to one plan (a schematic of branch and cut); ≤ 0.5 % and 364 ms. |
| 1:35.2 | Nicolas | Learned rules must pass replay and shadow tests. Then they run on the target alone: no host, no network, no cloud. | The recorded rule `when started(fleet-sync) then reclaim(nav-maps, 710 MiB)` passes replay and shadow and moves onto the target; host, network and cloud links are cut. |
| 1:43.2 | Nicolas | And if a MANGO process crashes, a guard restores the original limits from a journal. | The governor crashes; the guard reads the journal in `/dev/shmem`; original limits restored. |
| 1:48.5 | Nicolas | Kay, show them. | |
| 1:50.1 | Kay | This is a recording from a real QNX 8 machine. Same cockpit test, run twice. | Two runs replayed from their files: RAM per process under the machine total. Top: watching only. Bottom: MANGO enforcing. |
| 1:55.9 | Kay | A media indexer leaks while an update downloads. Watching only, free RAM runs out and the cluster drops frames. | Top: the leak fills memory, out of memory, frames lost count up. |
| 2:05.1 | Kay | With MANGO enforcing, the leak is frozen in seconds, the update waits its turn, and every frame renders. | Bottom: the decisions MANGO applied at their recorded times (leak frozen 5.2 s, update held 26.2 s, map cache capped 34.5 s); frames lost stays 0. |
| 2:12.8 | Kay | Frames lost to memory: 1,733 without MANGO. Zero with it. | 1,733 → 0 (3,600 frames per run, same test on bare-metal QNX 8.0). |
| 2:18.7 | Kay | On an eight-minute delivery-van drive, a learned rule used 264 MiB less RAM than static partitions, and still finished all six uploads. | −264 MiB; mean RAM bars 3,236 vs 2,973 MiB; 6/6 uploads. |
| 2:26.9 | Kay | We even killed MANGO's supervisor mid-drive. The rule kept running. | Drive timeline: the supervisor is killed at 200 s, the rule's line continues; 6/6 uploads, 6/6 rear-camera views on time. |
| 2:32.5 | Kay | We don't need more RAM. We need to use the RAM we already ship. MANGO: do more with less RAM. | The logo builds bar by bar; "Do more with less RAM."; repository address. |

## Where the numbers come from

| Claim | Source |
|---|---|
| 1,733 → 0 frames lost, replay curves, decision times | Bare-metal runs `20261209-064037-cockpit-baseline` and `20261209-064158-cockpit-managed` in `sessions/baremetal-amd/baremetal-sessions.zip` (`system.csv`, `processes.csv`, `cluster.log`, `stream.ndjson`) |
| Camera asks for 240 MiB | Surround view needs 251,449,344 B while reversing ([sdv-experiment.md](sdv-experiment.md)) |
| `devctl(DCMD_MEMGOV_REQUEST)`, `MsgDeliverEvent`, `devctl(DCMD_MEMGOV_RECLAIM_ACK)`, `MsgReply` | [libmemgov.h](../src/libmemgov/libmemgov.h), [memgov.c](../src/memgov/memgov.c) |
| Allocation refused by `procnto`; MANGO not in the allocation path | `prlimit` with `RLIMIT_FREEMEM` and `RLIMIT_DATA` ([qnx-review.md](qnx-review.md)) |
| 24,640 policies, ≤ 0.5 % gap, 364 ms | Bare-metal session `20261214-060157-fallback-drill-managed`: `policy_sets` = 24,640 (5 × 11 × 7 × 8 × 8), solved in 363.91 ms, status optimal (session recorded locally, not in this repository) |
| Rule `when started(fleet-sync) then reclaim(nav-maps, 710)` | [ruleset.mgr](sessions/sdv/sdv-20261212-150411-rules/kb/ruleset.mgr) |
| −264 MiB (3,236.35 vs 2,972.63 MiB mean), 6/6 uploads | Delivery-van drive, static partitions vs learned rule ([sdv-experiment.md](sdv-experiment.md)) |
| Supervisor killed at 200 s; 6/6 uploads, 6/6 rear-camera views | Run `sdv-20261212-180839-learn-disconnect-t200` |

## Before submission

1. Both presenters record their lines (same line IDs: C1–C3, N10–N19, K10–K16); the animation is re-timed to the recordings and the video rendered again.
2. Optional: a presenter camera, shown picture-in-picture only once a real recording exists.
3. Upload to YouTube as public and link it from [submission.md](submission.md).
