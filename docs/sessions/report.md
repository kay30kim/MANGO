| Metric | cockpit-baseline | cockpit-managed |
|---|---|---|
| Target (detected by memgov-identify) | not recorded | not recorded |
| Target profile (requested) | not recorded | not recorded |
| memgov | dry-run (observe only) | enforcing |
| Duration | 62.0 s | 62.0 s |
| Cluster frames attempted | 3570 | 3574 |
| Time in system sampling gaps | 0.0 s | 0.0 s |
| Cluster frames on time | 1742 | 3450 |
| Cluster attempts on time | 48.80% | 96.53% |
| Cluster counter source | cluster.log | cluster.log |
| Last cluster frame count in stream | 3570 | 3574 |
| Cluster frames lost to memory | 1774 | 0 |
| Cluster frames late (timing) | 54 | 124 |
| Minimum free RAM | 0.3 MiB (315392 B) | 236.8 MiB (248336384 B) |
| Peak RAM in use | 1023.3 MiB (1072963584 B) | 786.7 MiB (824942592 B) |
| Peak private RAM of normal + background processes | 821.2 MiB (861138944 B) | 582.8 MiB (611065856 B) |
| Time at LOW | 2.0 s | 24.5 s |
| Time at CRITICAL | 33.0 s | 0.0 s |
| Leak (media-indexer) peak | 583.7 MiB (612048896 B) | 84.7 MiB (88838144 B) |
| Leak frozen after | 4.0 s (dry-run: not applied) | 4.0 s |
| OTA buffer peak | 327.2 MiB (343089152 B) | 481.5 MiB (504885248 B) |
| OTA failed allocations | 97 | 99 |
| nav-cache peak | 160.6 MiB (168411136 B) | 160.6 MiB (168411136 B) |
| nav-cache cache drops on warning | 0 | 1 |
| Decisions (applied / refused) | 24 (0 / 0) | 21 (21 / 0) |
| Tier assignments | 4 (dry-run: not applied) | 7 |
| Caps (freezes) | 5 (dry-run: not applied) | 6 |
| Terminations | 1 (dry-run: not applied) | 0 |
| Level changes | 12 | 4 |
| Tier changes requested (optimizer) | 0 | 2 |
| Decision latency p50 | 40 us | 203 us |
| Decision latency p99 | 4511 us | 4708 us |
| Decision latency max | 4511 us | 4708 us |
| Reaction latency (kernel trigger to limit) p50 | 31 us | 44 us |
| Reaction latency p99 | 60 us | 267 us |
| Planner forecast checks (30 s windows) | 7 | 7 |
| Forecast error of min free, median |err| | 452.0 MiB (473952256 B) | 335.7 MiB (352034816 B) |
| Forecast error of min free, p90 |err| | 642.3 MiB (673542144 B) | 383.5 MiB (402169856 B) |
| Forecast bias, median (+ = optimistic) | +452.0 MiB | +335.7 MiB |
| memgov CPU time | 0.057 s | 0.071 s |
| memgov CPU (% of one core) | 0.091% | 0.114% |
| memgov private memory (max) | 3.0 MiB (3100672 B) | 3.0 MiB (3100672 B) |
| memgov lifetimes in the recording | 1 | 1 |
| Optimizer cycles | 13 | 13 |
| Optimizer median run | 1689 us | 7747 us |
| Optimizer proposals (sent) | 0 (0) | 9 (5) |
