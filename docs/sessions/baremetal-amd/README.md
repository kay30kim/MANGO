# Bare metal: AMD laptop, 2026-12-09

**Target.** A laptop with an AMD Ryzen 5 3500U (4 cores / 8 threads), 8 GB. QNX sees 7122 MiB
(7,468,675,072 B). QNX OS 8.0.0 boots from a USB stick built from [`image/`](../../../image/) (image SHA-256
193b4512...35c3) and runs from RAM. Networking is USB Ethernet (ASIX AX88772C), and the target is reached as
`qnx-amd.local`. No RAM limit is set.

**What ran.** Binaries were built with `scripts\build-qnx.ps1` (static, `qcc -Vgcc_ntox86_64`) from this
commit's sources. The sessions record `working_tree_dirty: true` because the RAM-scaling change was
committed after the runs.

    scripts\deploy.ps1 -HostAddress qnx-amd.local
    scripts\test-memgov.ps1 -HostAddress qnx-amd.local -NoBuild           # test-memgov.txt: 65 passed, 0 failed
    scripts\run-battery.ps1 -HostAddress qnx-amd.local -NoBuild -NoDeploy  # battery.md, battery.json, paired.json

**Results.**
- Integration checks: **65 of 65 passed** (`test-memgov.txt`, re-run 2026-12-12: original 48 plus target-side rule/agent unit tests, `memgov-identify`, `io_unblock`, `resume-memgov`, expired-lease takeover, `memgov-agent` `/dev/shmem` orphan detection via `DCMD_PROC_MAPINFO`, `_NTO_CHF_FIXED_PRIORITY` and `procmgr_ability()` lockdown, memgov as uid 1000 governing a root process, and the static tiers kept when memgov-guard gives up). The reclaim check sized its grant reserve to 90% from the measured free RAM.
- Battery: 10 of 10 scenarios passed, and all 12 judged runs passed (plus a 2026-12-10 bare-metal re-validation of `cockpit` and `fallback-drill` with the built-in offline `Adaptive ML` advisor and active-first ladder, both PASS with 0 lost and 0 late cluster frames; used for [`docs/img/memgov-studio.png`](../../img/memgov-studio.png) and [`docs/img/memgov-studio-ladder.png`](../../img/memgov-studio-ladder.png)).
- Scaling: the 7 scenarios marked `scale_with_ram` ran with sizes x6.95, and memgov ran with
  `leak.growth_mib=222` (`ram-memgov-battery.conf`). The factor and the RAM size are in each session's
  `meta.json` (`ram`).
- Offline check: `memgov-studio verify` re-judges the raw sessions in `baremetal-sessions.zip` to the same verdicts.

Digital cockpit A/B at x6.95 ([cockpit-report.md](cockpit-report.md)):

| | memgov observing only (dry-run) | memgov enforcing, solver planning |
|---|---|---|
| Cluster frames lost to memory | **1,733** of 3,600 | **0** of 3,600 |
| Cluster frames late (timing) | 0 | 0 |
| Minimum free RAM | 1.1 MiB | 1,718.5 MiB |
| Time at CRITICAL (< 12% free) | 33.0 s | 0.0 s |
| Leaking process | grew to 4,128.6 MiB | frozen at 635.8 MiB, 4.7 s after it started |
| Reaction latency (kernel trigger to limit), p50 / p99 | 52 / 75 µs (would-be) | 77 / 524 µs |
| memgov CPU | 0.171% of one core | 0.141% of one core |

Differences from the 1 GiB VM:
- **Late frames.** On the VM they are timing noise (54 and 124 late frames); here there are none.
- **slow-leak, rules only.** On the VM it reached CRITICAL for 16.5 s; here it never did. Scaling multiplies
  the workloads, not QNX's own use of RAM. At the start of a scenario QNX used 6% of this machine's RAM against 19% of
  the VM's, so the same scaled leak leaves more room. The managed run passes its checks either way.
- **ram-contract.** It keeps fixed 192 MiB caches by design, so with 7 GiB every strategy passes without
  reclaim. The 768 → 512 MiB capacity result needs the VM sweep.
