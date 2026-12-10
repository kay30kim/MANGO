# Demo video script (2:45)

The Devpost rules require a video under three minutes, footage of the project running on the device it
was built for, a public YouTube upload, and no unlicensed third-party music or trademarks. Record the
screen with a root SSH terminal on the QNX target beside memgov studio. Spoken length is ~330 words
(~120 WPM = 2:45).

## Before recording

1. Target: the bare-metal AMD Ryzen 5 3500U laptop booted from the custom QNX 8.0 USB image
   (`qnx-amd.local`, 7,122 MiB RAM). A QEMU guest (`scripts\qemu-target.ps1 start`) also works.
   Deploy once: `scripts\deploy.ps1 -HostAddress qnx-amd.local`.
2. Open three windows:
   - **A:** PowerShell in the repository root.
   - **B:** SSH terminal on the target as root (`cd /data/home/root/memgov`).
   - **C:** Browser showing memgov studio (`http://127.0.0.1:7340`).
3. Start memgov under `memgov-guard` (window B):

   ```sh
   (nohup ./memgov-guard -- ./memgov -c memgov-battery.conf > /tmp/memgov-guard.log 2>&1 < /dev/null &)
   ```

4. Launch Studio with the built-in offline **Adaptive ML** advisor (window A — zero API keys needed):

   ```powershell
   host\memgov-studio\target\release\memgov-studio.exe live --host qnx-amd.local --advisor ml --record video --open
   ```

## Shots

| Time | Screen | Voice-over |
|---|---|---|
| 0:00–0:15 | Replay of bare-metal `cockpit-baseline` (or `docs\sessions\battery\cockpit-baseline`): free RAM hits zero and red "frames lost" bars climb | "In a software-defined vehicle, one QNX 8.0 instance runs both the instrument cluster and infotainment. On QNX 8.0 every allocation takes physical RAM immediately and there is no OOM killer. When infotainment leaks, the cluster loses 1,733 frames to failed allocations." |
| 0:15–0:30 | Window B: `./memgovctl platform` (`bare-metal`, AMD Ryzen 5 3500U), then `cat /dev/memgov`; Studio header showing the bare-metal badge and process classes | "memgov is a QNX resource manager running natively on this QNX 8.0 laptop built from our custom BSP image. It registers /dev/memgov, discovers every process through procmgr events, and enforces memory classes with kernel-checked RLIMIT_FREEMEM tiers and RLIMIT_DATA caps." |
| 0:30–0:55 | Studio: Scenario battery → Digital cockpit → `managed` → Run. Leak line hits its dashed cap, OTA stops at the background tier, cluster stays at 0 lost and 0 late | "Same cockpit workload, enforced. memgov reacts to kernel triggers in 44 microseconds median, freezes the leaker in four seconds, holds the OTA burst at the background tier, and uses 0.11 percent of one core. The cluster loses zero frames and zero late frames." |
| 0:55–1:20 | Studio Planner panel (`Adaptive ML` + HiGHS MILP) and terminal showing `memgov-studio forecast-bench` output, then `docs/experiments.md` table (118.5 s → 0 s LOW) | "Above memgov sit two real learning layers that work completely offline. In Studio, our causal Hedge ML forecaster cuts 30-second forecast error by up to 42 percent on shared-memory drains, checked by a HiGHS MILP solver. On the target, memgov-agent and memgov-supervisor mine recurring bursts into shadow-verified rules — dropping LOW pressure from 118.5 seconds to zero, even after the PC disconnects." |
| 1:20–1:45 | README capacity table (`768 → 512 MiB`) and `ota-budget` (`6.98x` less RAM, identical CRC) | "Cooperative apps can also request memory before large bursts through DCMD_MEMGOV_REQUEST. memgov asks idle caches to release memory and credits only the kernel-observed private-memory drop. The same 750-request workload fits in 512 megabytes instead of 768 — 33 percent less RAM — and a budget-aware OTA verifier uses 6.98 times less RAM with the exact same CRC." |
| 1:45–2:20 | Studio: Scenario battery → Fallback ladder drill → `managed` → Run. Watch the ladder table and control lanes step down: Adaptive ML → MILP → memgov rules → plain QNX (memgov-guard restart) | "What if the controllers fail? Every rung degrades safely. Adaptive ML hangs: HiGHS takes over in two seconds. The solver hangs: Studio releases its lease and memgov rules take over. Studio freezes for ten seconds: the lease expires and memgov reverts remote caps. Finally memgov itself is SIGSTOP'd: memgov-guard detects it via TimerTimeout, restores journaled limits in milliseconds, and restarts memgov. Zero cluster frames lost." |
| 2:20–2:38 | Terminal showing `scripts\test-memgov.ps1` (`55 passed, 0 failed` on bare metal), `aarch64le` Arm QEMU evidence, and `memgov.c` QNX calls (`resmgr_attach`, `procmgr_value_notify_add`, `prlimit`, `MsgDeliverEvent`) | "Built strictly from QNX 8.0 primitives with zero kernel patches: 55 integration checks pass on bare metal, 48 on QNX Arm64 in QEMU, 10 of 10 battery scenarios, and 91 Rust plus 151 Python tests." |
| 2:38–2:45 | Studio full screen on bare-metal QNX | "memgov: four fault-tolerant layers of adaptive memory governance for QNX 8.0." |

## After recording

- Verify total runtime is under 3:00 and the live QNX terminal is legible beside Studio.
- Upload to YouTube as **Public** and paste the URL into the Devpost submission form.
