# Optional External AI Advisor (OpenAI) & Verification Gate

For local C control and the optional QNX rule advisor, see the [standalone runtime](../standalone.md).

**Historical experiments.** Studio's tactical LLM advisor was retired after the measured comparisons found no benefit over the MILP. The current optional AI runs exclusively in the QNX supervisor, diagnoses unresolved failures, remembers bounded evidence and proposes improvements and verified candidate rules. See [current architecture and validation](../ai-strategic-only.md).

The historical lab below evaluated a previous guarded tactical path. Its numerical results and limitations apply to the recorded build, not to the current runtime.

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

The historical Python harness and C++ tactical advisor are retired. The earlier pages preserve their original commands for reproducibility from Git history. The current Studio verifies archived raw evidence and evaluates forecasts without actuating from ML:

- memgov-studio verify-evidence docs/evidence/multi-benchmark/20261207-233235-4d05d6.zip
- memgov-studio forecast-bench <session directories>

See [standalone runtime](../standalone.md) for the current strategic provider configuration. The latest advisor tests use mocked providers, not real LLM outputs.
