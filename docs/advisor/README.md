# Optional External AI Advisor (OpenAI) & Verification Gate

For local C control and the optional QNX rule advisor, see the [standalone runtime](../standalone.md).

In memgov's 4-layer architecture ([architecture](../architecture.md)), autonomous online learning runs locally without API keys via **target-side verified rule learning** (`memgov-agent` + `memgov-supervisor`) and Studio's offline **Adaptive ML** (`advisor-ml`). An optional external LLM (OpenAI) sits behind the same deterministic verification gate, supporting configurable operating modes (`disabled`, `failure_triggered`, `event_driven`, `unrestricted`) in `memgov-supervisor` and one-shot manual consultation (`Ask AI once`) in Studio.

The advisor lab below was an experimental harness built to prove **end-to-end safety gating** of external LLM proposals against QNX 8.0: every LLM output is validated against a strict JSON schema, re-scored by Studio's simulator on fresh measurements, and applied only if it provably beats the HiGHS MILP solver without degrading any safety or service constraint. **The verification gate safely rejected 10/10 live OpenAI proposals** that failed to beat the exact MILP baseline — confirming that external AI can never destabilize deterministic memory governance.

These experiments build that rung step by step, each on real QNX guests:

| Experiment | What it adds | Result | Details |
|---|---|---|---|
| Contract | Request and candidate format; invalid proposals rejected offline | Contract and validation complete | [advisor-contract.md](advisor-contract.md) |
| Shadow comparison | The real API on recorded or freshly measured QNX snapshots; both plans scored by Studio's simulator; nothing applied | The verified run was a tie with the solver | [openai-shadow.md](openai-shadow.md), [qnx-shadow-comparison.md](qnx-shadow-comparison.md) |
| Live advisor | Solver-first control of a running guest; validated AI candidates trialled asynchronously, with rollback | Real API runs kept the solver; synthetic fault drills exercise application and rollback | [live-advisor.md](live-advisor.md) |
| Policy benchmark | Rules vs solver vs solver + OpenAI on one cache workload, repeated and matched | 9/9 runs and 3/3 matched groups valid; no AI benefit shown | [policy-benchmark.md](policy-benchmark.md) |
| Multi-application advisor | One guarded policy for three applications, critical application protected, whole-policy rollback | 16/16 fault-drill checks, 12/12 real-API checks; the real proposal tied the solver | [multi-app-advisor.md](multi-app-advisor.md) |
| Multi-application benchmark | 30 jobs: steady, burst and pressure profiles and three 10-minute soaks | 29/30 jobs and 9/10 groups valid; 480,600 requests; all 10 OpenAI proposals valid, none applied | [multi-app-benchmark.md](multi-app-benchmark.md), [stability-validation.md](stability-validation.md), [evidence](../evidence/multi-benchmark/) |
| Cache workload | The C cache service (`src/workloads/memory_workload.c`) on memgov budgets and verified reclaim | 15/15 integration checks | [cache-memgov.md](cache-memgov.md) |
| Memory-control reproduction | Budgets and reclaim on the map/media services, rerun with this toolchain | 6.98x less private RAM for the same OTA input; the 500 µs mean service-time target failed (904.2–1,392.8 µs) | [memory-control-verification.md](memory-control-verification.md) |

## Bottom line

The guarded path works end to end on QNX: measured input, API call, validation, simulation, trial,
rollback and lease fallback. **No OpenAI proposal has yet beaten the solver**, so no AI policy has
been applied in a measured comparison. Still open:

- an AI proposal that measurably improves memory without a service regression;
- the two RPC timeouts in the hybrid soak of the 2026-12-08 campaign;
- the 500 µs mean service-time target of the memory-control reproduction.

## What remains runnable

These experiments ran on a Python harness (runners in `host/*.py` and `scripts/advisor/`, 151 Python
tests) that needed an external QEMU template. That harness was retired on 2026-12-12, when the
repository was consolidated to C and C++; the pages below keep their commands as a record of how
each run was made, and the code is in the git history. What carries on:

```powershell
.build\studio\memgov-studio.exe advisor-api --help                          # the model advisor, behind "Ask AI once"
.build\studio\memgov-studio.exe verify-evidence docs\evidence\multi-benchmark\20261207-233235-4d05d6.zip
```

- **The model advisor** is `memgov-studio advisor-api` (alias `advisor-openai`;
  [`openai_advisor.cpp`](../../host/memgov-studio/src/openai_advisor.cpp)): the same request and
  candidate contract ([advisor-contract.md](advisor-contract.md)), strict JSON schema, one request per
  click, the key passed to `curl` on stdin and never written. It defaults to OpenAI's Responses API and
  `gpt-6.1-terra`, the setup of these campaigns; `--api chat --base-url <url> --model <m>` points it at
  any other OpenAI-compatible provider or a local server. Run it from the live studio as in the
  [manual demo](../manual-demo.md); the manual lab there is the multi-application setup of these
  experiments (`safety-ui`, `nav-cache`, `media-cache` on `memgov-multi.conf`).
- **The guards** (explicit request only, fresh identity, solver comparison, guarded trial and rollback)
  are in the studio and covered by `studio_test`.
- **The evidence** of the 30-job campaigns replays with `memgov-studio verify-evidence`, which checks
  every file's SHA-256 and recomputes each report from the raw logs ([evidence](../evidence/multi-benchmark/)).
- **The supervisor's AI modes** are tested end to end by `tests/memgov_ai_modes_test.c`.
