# Physical scenario regression — December 14, 2026

QNX 8.0 x86_64, AMD bare metal. Nine scenarios in managed mode and ram-contract in adaptive mode. The first ram-contract attempt mistakenly used managed; both tile services rejected the unresolved policy argument. The rerun used the declared adaptive variant, unchanged acceptance criteria. The runner now rejects unresolved variables before connecting to a target.

| Scenario | Mode | Acceptance checks |
|---|---|---:|
| ota-footprint | managed | 3/3 |
| ota-budget | managed | 5/5 |
| cockpit | managed | 5/5 |
| slow-leak | managed | 5/5 |
| bursty-apps | managed | 4/4 |
| ota-under-load | managed | 5/5 |
| slow-growth | managed | 4/4 |
| shm-gap | managed | 5/5 |
| fallback-drill | managed | 5/5 |
| ram-contract | adaptive | 9/9 |

The JSON summary retains the acceptance checks, observed metrics and SHA-256 of each local raw stream. Raw sessions remain in the Yoga checkout; this compact summary does not replace them. The first failed invocation is disclosed above; the final accepted set is split across two battery runs, not a full all-mode matrix.

The offline forecaster was compared on 432 windows from archived and new recordings. Its aggregate absolute mean error was 326.1 MiB versus 317.4 MiB for the linear model; it remains offline-only.
