# Long-running SDV cockpit (live demo)

## Dashboard

After the normal demo deployment, double-click `scripts\Start-MANGO.cmd` on Windows, or run
`.\.build\studio\mango-host.exe live --host qnx-amd --no-optimizer` and, in a second terminal, `.\.build\studio\mango-studio.exe --open`.
Use the SSH alias and port of your own dedicated idle target. The browser connects to the host's loopback server.
The standalone QNX session server serves the same screen for observation and recording. It cannot start battery workloads.

* **City Driving → Compare** runs the same 52-second trip twice, first with observation only and then with enforcement. Use **Run** for one trip with the selected policy. This is the first entry in Featured demos.
* **Bus Drive → Run** starts a 40-second trip. The cluster represents ignition. After startup the map cache loads, then the driver assistance display, media index and camera buffers allocate memory. The memory is measured on QNX. The bus, lane assistance and sensor inputs are simulated. The speaker button enables a short chime. **Drive Events** shows the last five notifications. Select **MANGO Activity** to inspect governor decisions.
* **Drive + Update → Compare** keeps navigation, ADAS display, media, camera and a simulated call active. A wireless update then requests a large buffer. Check for an applied update cap, a map cache release reported by the app and the final cluster allocation failures.
* **Drive + Media Leak → Compare** replaces the update with a continuously growing media index. Check when the first media cap is applied and compare the process peaks. This isolates slow growth from a sudden update request.
* **Cockpit Stress → Compare** runs the 60-second observation leg and then the 60-second managed leg. The switch selects the next single run. OFF still records MANGO decisions in dry-run mode. Stop cancels the remaining work. Let cleanup finish before closing the host.
* **Cockpit Live → Run** selects two cycles (160 seconds) or six (480 seconds). This scenario only supports Managed. The 3D view illustrates scheduled phases. RAM, CPU, frame counters and activity come from QNX telemetry. A rear-view illustration requires a measured increase above the camera's idle footprint.
* **History** shows up to 20 completed jobs observed by this browser for the target. Recordings are in the host's sessions directory. The comparison uses the time-weighted mean of (total − free) over each recording. A sampling gap makes that mean unavailable. Policy latency is the median decision time excluding request triggers. Frame loss counts cluster allocations that failed, separately from late frames.
* **Strategic AI** opens the QNX supervisor information in Intelligence. Studio does not call an external model when you open that page.

## City Driving

Start the current Windows Studio on an idle test target with the ordinary demo already deployed. No new QNX executable or configuration file is needed. In one PowerShell window, with the SSH alias and port configured for the target, run

    .\.build\studio\mango-host.exe live --host qnx-amd --no-optimizer
    .\.build\studio\mango-studio.exe --open      # second terminal

Keep the terminal open. Choose **City Driving · 52s → Compare**. Wait for both legs and cleanup before closing Studio. The battery CLI equivalent is `mango-host.exe battery --host qnx-amd --only city-driving --modes baseline,managed`. Run only one host at a time.

| Nominal offset | Simulated event | QNX workload on the 1 GiB reference machine |
| --- | --- | --- |
| 0 s | Ignition | cluster starts reporting frames |
| 3–9 s | Reverse, then shift to drive | hmi-app allocates 64 MiB for the rear display and returns to idle |
| 12 s | Navigation | nav-cache holds 184 MiB of tiles for the original route |
| 16 s | Front ADAS | camera-pipeline keeps 144 MiB while driving |
| 20 s | Music | media-indexer holds a 96 MiB library and playback cache |
| 26–42 s | Call | voice-assistant holds 32 MiB. Music pauses and resumes in the illustration. Media buffers stay resident. |
| 32 s | Route recalculation | map-updater requests 208 MiB for new tiles while previous tiles are cached |

The animation follows measured QNX app buffers. Sampling and process startup shift the visible times. There is no actual camera feed, call, audio playback, route computation, software installation or injected leak. The map process represents background prefetch. Its retries are counted separately from cluster frame loss and can increase while a limit is active. The route-ready cue requires an application report covering the requested full chunks.

The 64 MiB rear display and 32 MiB call return on their own in both legs. The report tracks transitions from held buffers to zero held and zero target for the same PID. The map cache has no scheduled expiry during the trip. The warning counter uses the bytes reported by nav-cache. Neither figure is the time-weighted mean RAM difference. Late frames and policy decision latency can increase. Compare both directions of change.

Use a dedicated idle target with at least 1000 MiB. For repeatable pressure across lab machines, the rear display, media and call stay fixed. The other buffers scale by (target MiB − 304) / (1024 − 304), rounded down to hundredths with a minimum factor of one. The fixed sizing allowance includes 176 MiB for system overhead and 128 MiB for media and the call. This is a synthetic stress profile. It does not measure the actual sizes of production automotive applications. A run with no memory warning may fail the cache-release expectation.

## Bus Drive

Use an idle, dedicated target with the regular demo binaries. This scenario is opt-in and uses `memgov-battery.conf`. On a 1 GiB target the intended sequence is:

| Offset from workload launch | Application | Memory model |
| --- | --- | --- |
| 0 s | cluster | Instrument display and ignition cue |
| 4 s | nav-cache | 112 MiB of map tiles |
| 10 s | hmi-app | 88 MiB of ADAS display buffers |
| 16 s | media-indexer | 144 MiB media burst |
| 22 s | camera-pipeline | 128 MiB camera buffer pool |

Map, media and camera buffers are released in that order. Sizes scale with RAM. Launch and sampling delays shift the visible timestamps. Each signed delta uses the change in the app's private memory across samples, including allocations spanning multiple samples. A newly observed process starts from zero. The chart marker follows the measurement on the total used RAM curve. Playback, physical camera capture and vehicle control are outside the workload. Use Cockpit Stress to demonstrate a leak under pressure.

    .\.build\studio\mango-host.exe battery --host qnx-amd --only bus-drive --modes managed

## Driving under memory pressure

These two optional tests intentionally exhaust memory during the observation leg. Use a disposable QNX test system or a dedicated idle lab target. Both run the same workload commands in each leg. On a 1 GiB target the nominal schedule is as follows. The exact timings depend on process startup and sampling.

| Offset | Drive + Update (44 s) | Drive + Media Leak (48 s) |
| --- | --- | --- |
| 0 s | Instrument cluster | Instrument cluster |
| 3 s | 128 MiB map cache | 128 MiB map cache |
| 7 s | 64 MiB ADAS display buffers | 64 MiB ADAS display buffers |
| 11 s | 96 MiB media index | Media index grows at 20 MiB/s |
| 15 s | 112 MiB camera buffers | 112 MiB camera buffers |
| 19 s | 48 MiB call buffers | 48 MiB call buffers |
| 24 s | 640 MiB update request | Media growth continues |

The update process models over-the-air (OTA) staging memory. There is no actual download or installation. The generic voice-assistant workload models call buffers. Neither scenario performs telephony or driving functions. Map and media hold times extend past the test. Navigation can release its tile cache when it receives a memory warning. The dashboard uses the application's own release report for the byte count. A cap constrains further growth and does not itself report any memory returned.

OFF records proposed actions. The ON cap notification requires a successful applied decision. The in-progress loss counter comes from cluster reports. The final count uses the terminal cluster log, including the tail after the last report. Full-run means include startup and cleanup. Check frame delays separately and report policy latency even when it rises.

    .\.build\studio\mango-host.exe battery --host qnx-amd --only drive-update --modes baseline,managed
    .\.build\studio\mango-host.exe battery --host qnx-amd --only drive-leak --modes baseline,managed

## Command line

The historical 60 s cockpit stress test is unchanged. cockpit-live is an opt-in, 480 s (six 80 s cycles) real-time Studio scenario. Fixed 2500 MiB laboratory carve-out; requires at least 6144 MiB total RAM. Use a dedicated idle target. The CLI refuses an existing governor before opening the live stream. Do not run concurrent scenarios against the same target.

Run from the repository after building Studio and deploying the two updated SDV programs and config (scripts/deploy.ps1, on an idle target):

    .\.build\studio\mango-host.exe battery --host qnx-amd --only cockpit-live --modes managed
    .\.build\studio\mango-studio.exe --open      # second terminal: watch it in the browser

For 20 minutes add --seconds 1200. For a two-cycle smoke run add --seconds 160. Durations must be multiples of 80, up to 3200 s (40 cycles); the workload arrays are finite. The long demo is excluded from the default regression battery.

Cycle: navigation and replanning while driving, assistant queries at 20 and 70 s, one OTA segment scheduled at 12 s, fleet compression at 40 s, camera at 43 s. The OTA client uses actual SHA-256, Ed25519 and zlib, and releases staging memory between scheduled segments. Fleet uses actual liblzma, preset 6 for a generated 40 s driving log and preset 9 every third stop for a simulated 120 s backlog (4 MiB buffer ceiling). Periodic compression feeds liblzma in chunks and checks its stop deadline; a late upload is a failure, not an indefinitely blocking task. No injected permanent leak. The cluster uses three preallocated frame buffers. All vehicle inputs are synthetic; no actuator or actual OTA installation is involved.

Design references (not vendored applications):
- Autoware map loader: https://github.com/autowarefoundation/autoware_core/tree/main/map/autoware_map_loader — partial/differential loading of tiled maps.
- Linux can-utils: https://github.com/linux-can/can-utils — candump format used by the generated CAN log.
- Uptane standard: https://github.com/uptane/uptane-standard — staged image verification; this demo uses a local test key, not a production Uptane implementation.
- XZ Utils: https://tukaani.org/xz/ — actual liblzma encoder.
- whisper.cpp: https://github.com/ggml-org/whisper.cpp — model memory reference, not actual speech recognition.
- COVESA VSS: https://github.com/COVESA/vehicle_signal_specification — vehicle-data design reference; no VSS broker.

The camera uses synthetic buffers, the map uses generated tiles, the voice service models inference costs, and network/flash speeds are modeled. No claim of GPU rendering, actual driving, full Uptane compliance, or safety certification. Studio records the real RAM, IPC and MILP decisions. Terminal service summaries measure full camera, fleet, assistant and OTA coverage; all scheduled fleet and assistant operations must complete, all OTA segments must verify, and camera events must satisfy the synthetic 2 s deadline. No real-time or physical reserve guarantee.

## Validation: live QNX guest, 2026-12-14

Session: `sessions/20261214-190449-cockpit-live-managed`. QEMU 11.1 TCG, x86_64, 7168 MiB, 4 vCPUs, 160 s workload (162 s recorded), two cycles. Final `verify` on the original live recording passed all seven criteria. The initial runner reported an error because the unmanaged carve-out was absent from managed process telemetry; the corrected verifier checks its independent log (2496 MiB held, zero failed allocations, 40 allocations and 40 frees). No workload results were changed.

- Camera: 2/2, max time to first frame 727 ms.
- Assistant model workload: 4/4 requests, no failures.
- Navigation: 16 replans, 75.64% route cache hits.
- Fleet: 2/2 simulated uploads, real liblzma compression, no memory errors.
- OTA: 2/2 verified segments, 256 MiB generated payload, zero stalls.
- Cluster: 9409 attempted frames, 187 late, zero memory allocation failures. TCG timing is not a bare-metal real-time guarantee.
- Host optimizer: 32 cycles. Minimum free RAM: approximately 783 MiB.
- Studio tests: 61/61; x86_64 and ARM64 builds of modified workloads passed with warnings as errors.

The third-cycle preset-9 fleet workload and full default 480 s scenario were not exercised in this run. Physical target was occupied by the separate mango runtime; no deployment or shutdown of that instance was performed. The dedicated guest was used instead.
