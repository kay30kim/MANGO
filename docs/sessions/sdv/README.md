# Delivery-van cockpit runs (bare metal, 2026-12-12)

Evidence for [docs/sdv-experiment.md](../../sdv-experiment.md). Each folder is one 480 s drive
recorded by `scripts\run-sdv.ps1` on the AMD laptop (QNX OS 8.0, 7122 MiB, carve-out 3026 MiB
unless noted).

| Run | Policy | Notes |
|---|---|---|
| `sdv-20261212-151246-static` | static | |
| `sdv-20261212-153100-static-r2` | static | repeat |
| `sdv-20261212-152124-uncoordinated` | uncoordinated | |
| `sdv-20261212-153933-uncoordinated-r2` | uncoordinated | repeat |
| `sdv-20261212-144605-memgov` | memgov | final tiers (background 97.0 %, normal 98.0 %, grant reserve 7 %) |
| `sdv-20261212-145438-learn` | learn | memgov-agent + memgov-supervisor; produced `kb/ruleset.mgr` |
| `sdv-20261212-150411-rules` | rules | the learn run's ruleset, loaded from the start |
| `sdv-20261212-162711-memgov-r2` | memgov | repeat |
| `sdv-20261212-163555-rules-r2` | rules | repeat |
| `sdv-20261212-164443-static-m512` | static | carve-out 3538 MiB (domain 512 MiB smaller), map cache 704 MiB |
| `sdv-20261212-165321-memgov-m512` | memgov | carve-out 3538 MiB |
| `sdv-20261212-170156-rules-m512` | rules | carve-out 3538 MiB, ruleset learned in the 4114 MiB domain |
| `sdv-20261212-143031-memgov` | memgov | earlier tiers (background 95.0 %, normal 97.0 %, reserve 6 %): silent starvation at stops 5 and 6 |

### Held-out route (seed 99)

These runs use the upgraded OpenSSL 3 and zlib OTA workload. Each policy ran once. The disconnect run started in `learn` mode with the seed 7 knowledge base.

| Run | Uploads | Uploader allocation failures |
|---|---:|---:|
| [Reactive](sdv-20261212-175131-memgov-heldout-hardened/summary.json) | 4/6 | 31 |
| [Frozen rule](sdv-20261212-180004-rules-heldout-hardened/summary.json) | 6/6 | 0 |
| [Agent and supervisor stopped at 200 s](sdv-20261212-180839-learn-disconnect-t200/summary.json) | 6/6 | 0 |
| [Forecast planner](sdv-20261212-182032-planner-heldout-planner/summary.json) | 6/6 | 26 |

## Files in a run

Some files depend on the policy. The disconnect run also includes the [event marker](sdv-20261212-180839-learn-disconnect-t200/disconnect.log) and [test parameters](sdv-20261212-180839-learn-disconnect-t200/meta.json).

| File | What it is |
|---|---|
| `summary.json` | every metric, from `memgov-studio sdv-report` |
| `timeline.csv` | memgov's 2 Hz samples inside the drive: exact ns, free bytes, level, each program's private bytes |
| `stream.ndjson.gz` | memgov's full record stream (`memgovctl stream 0`): samples, decisions, events |
| `workloads/*.log` | each program's own log and JSON summary (`fleet-sync-<stop>.log` per stop) |
| `kb/` | the knowledge base of the run (incidents, supervisor state, demand profiles, ruleset) |
| `meta.json`, `harness.log`, `drive.log` | run parameters and the harness's own log |
| `cpu.txt`, `mem.txt`, `status-end.txt` | memgov's CPU time and memory at the end, its last status |

## Replay the controller failure

[Build Studio](../../../README.md#quick-start) and run from the repository root in PowerShell. Studio reads the compressed streams directly.

```powershell
$runs = 'docs\sessions\sdv'
.build\studio\memgov-studio.exe sdv-report --no-write `
  "$runs\sdv-20261212-175131-memgov-heldout-hardened" `
  "$runs\sdv-20261212-180004-rules-heldout-hardened" `
  "$runs\sdv-20261212-180839-learn-disconnect-t200"
```

Add `--json` for machine-readable results. Omitting `--no-write` regenerates `summary.json` and `timeline.csv` inside each input directory.
