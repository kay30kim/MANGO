| it | min free MiB (%) | LOW ms | CRIT ms | entered LOW | rule fired / would | by rule MiB | by planner MiB | all reclaim acks MiB | fallbacks | map-updater fails |
|---:|---:|---:|---:|:---:|:---:|---:|---:|---:|---:|---:|
| 1 | 1507 (21.2%) | 12000 | 0 | yes | 0 / 0 | 0 | 0 | 0 | 0 | 0 |
| 2 | 1507 (21.2%) | 11999 | 0 | yes | 0 / 0 | 0 | 0 | 0 | 0 | 0 |
| 3 | 1505 (21.1%) | 11499 | 0 | yes | 0 / 1 | 0 | 0 | 0 | 0 | 0 |
| 4 | 2204 (30.9%) | 0 | 0 | no | 1 / 0 | 726 | 0 | 726 | 0 | 0 |
| 5 | 2245 (31.5%) | 0 | 0 | no | 1 / 0 | 720 | 0 | 720 | 0 | 0 |
| 6 | 2203 (30.9%) | 0 | 0 | no | 1 / 0 | 726 | 0 | 726 | 0 | 0 |
| 7 | 2203 (30.9%) | 0 | 0 | no | 1 / 0 | 726 | 0 | 726 | 0 | 0 |
| 8 | 2237 (31.4%) | 0 | 0 | no | 1 / 0 | 726 | 0 | 726 | 0 | 0 |
| 9 | 2237 (31.4%) | 0 | 0 | no | 1 / 0 | 726 | 0 | 726 | 0 | 0 |
| 10 | 2245 (31.5%) | 0 | 0 | no | 1 / 0 | 723 | 0 | 723 | 0 | 0 |

10 iterations, 3 entered LOW (0 CRITICAL), learned rule fired in 7, 35498 ms at LOW in total.

| signal | fallback after (ms) | memgov's reason |
|---|---:|---|
| pc_lost | 45190689.603 | lease released by sup-pc (primary) |
