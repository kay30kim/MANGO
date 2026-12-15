# Long-running SDV cockpit (live demo)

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
