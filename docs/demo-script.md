# Demo video script (2:55, mockup)

1920×1080, 30 fps. The current cut runs 2:54.8 with 59 s reserved for Kay's demo, inside Devpost's 3-minute limit. Two presenters: Kay (Vancouver) calls, demonstrates on his own computer and reports the results; Nicolas (Valparaíso) explains. The video is built in Remotion in a local workspace that is not part of this repository.

**Style.** One light ground taken from the MANGO logo ([mark](img/mango-mark.svg)). Orange is MANGO and what it does; red is a refusal only; everything else is ink or grey. Diagrams explain one idea each and move with the narration. One caption style. The problem is drawn from a recorded run, not a schematic. The logo and the tagline appear only on the end card.

**Kay's demo** is a full-screen recording of his computer with its own sound, inserted as is (no overlay). Everything else takes 115.8 s, so with the temporary voices it can run up to 59.2 s and keep the video at 2:55 or less.

## Script

Times are from the current cut with temporary synthetic voices; they shift when the real voices and Kay's recording are in. Captions use figures; the presenters read the numbers in words.

| Time | Who | Line | On screen |
|---|---|---|---|
| 0:02.8 | Kay | Hey Nicolas, have you seen what's happening with RAM prices? | Light map. Kay in Vancouver dials; the line reaches Valparaíso. A ring on whoever speaks. |
| 0:05.9 | Nicolas | Yeah. And software keeps getting more demanding. | |
| 0:08.5 | Kay | So we're going to need more memory? | |
| 0:10.2 | Nicolas | Maybe. But how much of the RAM we already have is actually being used? | |
| 0:14.4 | Kay | Probably less than we think. | |
| 0:17.0 | Nicolas | Take a delivery van. Its camera, voice assistant, log uploader and map cache share four gigabytes. | Stacked memory over one 80 s delivery cycle (the recorded fixed-partition run) sweeps in, 0 to 4,114 MiB. Bands, bottom up: QNX/cluster/OTA, voice assistant, map cache, rear camera, log uploader, free. Phase strip: driving / at the stop. |
| 0:24.3 | Nicolas | With fixed partitions, the camera holds its memory the whole drive. About a gigabyte sits free, saved for the uploader at the next stop. | The camera's 272 MiB is hatched wherever it is held but unused. The free band: "about 1 GiB idle while driving". The uploader appears only at the stop. |
| 0:32.2 | Nicolas | The map cache can't use any of it, so seventy percent of its route lookups miss. | Cache in focus, dashed cap "fixed at 1,216 MiB"; "route tiles found in the map cache: 30%". |
| 0:37.4 | Nicolas | MANGO lends that memory to the cache while the van drives, and takes it back before the camera or the uploader needs it. | The chart becomes the recorded MANGO run with the learned rule: the orange cache grows while driving, is taken back at 40.5 s, the camera takes 240 MiB in reverse, the uploader runs. 30% → 89%. |
| 0:45.0 | Nicolas | MANGO is a native QNX resource manager, no kernel changes. It sets limits with prlimit, and procnto enforces them. | Four programs with their class (camera critical, "no limit"); MANGO (`/dev/memgov`); QNX microkernel (`procnto`). `prlimit()` sets caps; the uploader's `malloc()` is refused by `procnto`. |
| 0:53.9 | Nicolas | When the van reverses, the camera asks first. MANGO holds the reply, tells the cache to free tiles, checks what was really freed, and then says yes. | Message sequence: request 240 MiB `devctl(DCMD_MEMGOV_REQUEST)`, reply held, release cold tiles `MsgDeliverEvent`, `munmap()`, released `devctl(DCMD_MEMGOV_RECLAIM_ACK)`, measured what was freed, granted `MsgReply`. |
| 1:04.6 | Nicolas | The uploader is third-party code and can't ask. The supervisor learned a rule for it: when the uploader starts, reclaim 710 megabytes from the cache. | "Log uploader, third-party code, never calls MANGO": its recorded memory over the 8-minute learning run, six 710 MiB bursts. The rule types out: `when started(fleet-sync, 5000) then reclaim(nav-maps, 710)`. |
| 1:14.5 | Nicolas | New rules must pass a replay and a shadow run before they act. If a failure stays unsolved, an optional AI model can propose a rule, and it goes through the same checks. | Gates: syntax and safety → replay on past incidents → shadow run on the target → active. On "if a failure stays unsolved" a dashed box appears: "AI model (optional): only after an unsolved failure; tested with recorded answers"; on "the same checks" its arrow joins the first gate. |
| 1:26.3 | Nicolas | All of this runs on the target. MANGO Host is optional: it plans limits with HiGHS every five seconds. | QNX 8.0 target, "MANGO Target": resource manager, supervisor, guard. Then a dashed "PC (optional)" with MANGO Host; telemetry up, limits down, over SSH. |
| 1:33.4 | Nicolas | Kay, show them. | |
| 1:34.4 | Kay | *(his own recording, 59 s reserved)* | Full-screen recording of Kay's computer with its sound. Placeholder in the mockup. |
| 2:34.0 | Kay | In our stress test, the cluster lost 1,733 frames while MANGO only watched, and none once it enforced limits. | Table: cluster stress test, frames lost to failed allocations, MANGO observing / enforcing: x86_64 laptop (bare metal) 1,733 / 0; Arm64 (QEMU) 1,711 / 0. |
| 2:41.6 | Kay | On the van drive, the learned rule used 264 megabytes less RAM than fixed partitions, and cache hits went from 30 to 89 percent. | Table: delivery-van drive, 8 minutes, fixed partitions / MANGO + rule: mean RAM in use 3,236 / 2,973 MiB (264 MiB less); route tiles found 29.9% / 89.3%; uploads 6/6 / 6/6; rear view within 2 s 6/6 / 6/6. |
| 2:49.7 | Nicolas | MANGO. Do more with less RAM. | The table goes; the logo builds on "MANGO"; "Do more with less RAM" appears under it; then github.com/kay30kim/MANGO in small type. The end card holds about 3 s after the line. |

## Where the numbers come from

| Claim | Source |
|---|---|
| Six programs, 4,114 MiB cockpit domain, 80 s cycle, reverse at 43 s for 15 s, uploader about 709 MiB for about 20 s, never calls memgov | `sdv-experiment.md` |
| Chart data (one cycle, 160–240 s) | runs `sessions/sdv/sdv-20261212-151246-static` and `sessions/sdv/sdv-20261212-150411-rules` (`timeline.csv`, `summary.json`), converted to chart data in the video workspace; the converter asserts the numbers below |
| Camera holds 272 MiB with fixed partitions; asks for 240 MiB when reversing | static timeline; `sdv-experiment.md` |
| About 1 GiB free while driving with fixed partitions | static timeline: free ≈ 1,039 MiB while driving |
| Map cache fixed at 1,216 MiB; 29.86 % vs 89.34 % route tiles found ("seventy percent miss") | `summary.json` of both runs |
| Mean RAM in use 3,236.35 vs 2,972.63 MiB (264 less); uploads 6/6 and rear view within 2 s 6/6 in both | `summary.json`; `sdv-experiment.md` (2.0 s requirement, FMVSS 111) |
| Learned rule, 710 MiB | `sessions/sdv/sdv-20261212-145438-learn/kb/ruleset.mgr` and the rules run |
| Gates: grammar → static safety → replay → shadow → active | `ai-strategic-only.md`, `platform.md` |
| AI model only after an unsolved failure; it can propose rules but not set limits; tested with recorded answers | `ai-strategic-only.md`. A live provider call has not been verified, so the video says "optional" and "tested with recorded answers". |
| Native resource manager, `prlimit`, `procnto` enforces, no kernel changes; reclaim message names | `platform.md`, resource manager source |
| Critical processes have no limit | `architecture.md` ("a critical process is never capped or demoted") |
| Everything that protects critical apps runs on the target; Host optional; forecasts every five seconds with HiGHS | [README](../README.md) |
| 1,733 → 0 and 1,711 → 0 frames lost to failed allocations (3,600 frames per run), observe-only vs enforcing | `sessions/baremetal-amd/cockpit-report.md`, `sessions/qemu-aarch64/cockpit-report.md` |
| `github.com/kay30kim/MANGO` | Resolves (checked with `git ls-remote` on 2026-12-15). The repository's own remote is still named `QNX-AI-Adaptive-Memory-Manager`. |

Not claimed in the video: several Host sessions on one PC, and Host running on the QNX target (neither has been recorded under load).

## Before submission

1. Kay records the demo; both presenters record their lines (IDs C1–C5, N10–N18, N20, K21–K22, N23); the animation is re-timed to the recordings and the video rendered again.
2. Upload to YouTube as public and link it from [submission.md](submission.md).
