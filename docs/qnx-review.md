# QNX 8 submission review

## Results on the AMD target

The local relay was redundant. Removing it preserved the agent and supervisor as independent
failure domains and reduced the sum of private mappings by **1,432 KiB (9.2%)** in this sample.
The core itself grew by 40 KiB. The larger fallback buffer can cover every tracked process even
when a single tick's 64-action buffer would be insufficient.

| Same QNX 8 x86_64 target | [Baseline](sessions/qnx-review/before-bench.txt) | [Revised](sessions/qnx-review/final-bench.txt) |
|---|---:|---:|
| Persistent standalone processes / threads | 6 / 11 | 5 / 10 |
| Launcher / guard / governor private KiB | 808 / 1,064 / 3,628 | 808 / 1,064 / 3,668 |
| Agent / supervisor / bridge private KiB | 2,996 / 5,452 / 1,584 | 2,996 / 5,564 / 0 |
| Total private KiB | 15,532 | 14,100 |
| Status round trip, three p50 values in µs | 3.407, 3.397, 3.397 | 3.387, 3.527, 3.376 |
| Status round trip, three p99 values in µs | 5.961, 5.340, 6.222 | 4.538, 7.063, 4.729 |
| Cluster frames / allocation failures / late frames | 600 / 0 / 0 | 600 / 0 / 0 |

One snapshot per build, three seconds after detecting readiness. Counts use `pidin mem` and
private mappings use `/proc/PID/vmstat` field `as_stats.map_private` in 4 KiB pages. This is
neither total physical footprint nor a measure of reclaimed memory. Shared-library costs are
excluded. The supervisor now links shared libsocket, already required by the agent.
[Status benchmark](../tests/memgov_status_bench.c) runs 100 warmups and 10,000 synchronous
devctls per trial on one open descriptor, measured locally with CLOCK_MONOTONIC. The path
goes directly to the core. The p99 ranges overlap and the worst revised trial was slower.
There is no evidence here for a latency improvement or a deadline guarantee.

The cluster allocated and touched a 4 MiB buffer per frame at 60 Hz for ten seconds.
In a [separate core-only run](sessions/qnx-review/core-only.txt), a simultaneous synthetic
20 MiB/s leaker finished with 76 MiB allocated and 60 failed allocation attempts. The cluster
completed all 600 frames with no failures or lateness. The same governor stayed up without
a lease, guard, agent or supervisor. This exercises process containment with ample system RAM.
It does not reproduce whole-machine exhaustion or the historical eight-minute cockpit drive.

### Regression and fault injection

| Suite | [Baseline](sessions/qnx-review/baseline.txt) | [Revised](sessions/qnx-review/target.txt) |
|---|---:|---:|
| Integration | 65 | 83 |
| Standalone | 99 | 105 |
| Advisor, including simulated providers | 53 | 57 |
| Total passing checks | 217 | 245 |

These are check counts from successful suite executions. [Windows host results](sessions/qnx-review/host.txt)
cover ten C suites and 72 Studio cases. The fake SSH deployment test passed both architecture
selections and failure paths. The final standalone bundle was also deployed over SSH, started with
the shipped defaults, observed holding the local lease and stopped cleanly. Both x86_64 and
aarch64le compiled with qcc and warnings as errors. Arm execution, POSIX make execution, QEMU,
the remote SSH supervisor topology, real AI providers and the full scenario battery were not
retested in this pass.

* The original policy engine failed the newly added class and freeze ownership assertions.
  They now pass on Windows and QNX. New real devctls check released and partial tokens,
  malformed input, version rollback, stale batch replay, the existing two-decision rate limit
  and restoration of both tiers.
* A competing guard left the live owner's journal and limits intact. Startup with a missing
  journal directory failed without changing either limit. Losing the directory **after** initial
  enforcement returned ENOENT to the triggering client and restored the previous limits.
  The torn-record test also checked file preservation. These tests do not simulate power loss.
* During 6.5 seconds of agent SIGSTOP the core PID stayed fixed, its sequence advanced, the
  lease expired and the kernel data limit remained in force. SIGCONT restored the link and
  lease. Separate SIGKILL tests covered the agent, supervisor, governor and guard.
* An [intermediate repeat failed](sessions/qnx-review/solver-failure.txt). A solver cap based on
  a sample about 405 ms old failed preflight during rapid growth. The supervisor had started its
  15-second holdoff despite the explicit refusal. It now evaluates on fresh samples and allows
  recomputation on the normal five-second cycle after a confirmed refusal. Ambiguous replies
  retain the holdoff. The original 22-second test deadline and kernel preflight checks remain.
  [Three focused repeats](sessions/qnx-review/solver-repeat.txt) and the complete standalone
  suite then passed. These repeats are excluded from the total.

The final integration suite passed before the supervisor correction. Its binaries and scenarios
were unchanged by that correction. The complete standalone and advisor suites were rebuilt
and rerun afterward. The linked text files retain check lines and benchmark counters, with
build chatter, machine paths and unrelated metadata omitted.

## Starting point and execution plan (14 December 2026)

Baseline commit `272e060` on Windows with SDP 8.0, MinGW-w64 and CMake. The unmodified host build passed ten C suites and 72 Studio cases. A fresh target build and deployment reproduced all 217 checks on QNX 8.0.0 x86_64 (AMD, eight logical CPUs, 7122 MiB reported). The following plan was committed before implementation in `a63a56d`.

1. Capture the standalone process tree, memory counters and cluster frame results on the idle target with the original binaries. Repeat with the same configuration after changes.
2. Keep the single-dispatch resource manager as the sole enforcement and admission authority. Protect configured caps, reject stale rule writes at the point of use and exercise real devctls. Audit journal failures and duplicate owners before permitting changes to other processes' soft limits.
3. Remove the local shell/pipe relay. Connect the QNX supervisor directly to the agent's private Unix socket using the same protocol. Keep SSH bridging for remote controllers. Test a stopped agent, lease expiry, continuing enforcement, reconnection and shutdown.
4. Rebuild and repeat host and bare-metal regression suites. Check both QNX build paths, document measured results and limits, and commit verified increments locally.

## Boundary decisions

* Keep discovery, persistence of learned knowledge, bounded client queues and external sessions in the agent. The supervisor fits models, runs the local solver and may run slow external advisors. Merging the two would tie observer availability and lease handling to advisor crashes and lose the ability to move the supervisor off target. Neither belongs in the synchronous allocation control path.
* Keep the foreground launcher. It owns process groups, verifies readiness and ownership, handles a dead guard and unwinds partial starts. A one-shot shell would need another service manager to take those duties. The guard independently detects a stuck dispatch loop or stalled sequence and handles limit recovery and restart exhaustion.
* The installed x86_64 SDP has SLM and PLMS. Neither launcher nor HAM was found in the running image. Adding a second restart authority would complicate limit recovery. A future image can assign launch dependencies to one native manager after testing journal handoff, hang detection and restart limits.
* Preserve the portable policy engine, SDK and optional host HiGHS optimizer. Avoid new core dependencies. Allocation thresholds, grants and model predictions are not physical reservations. Only measured private-memory decreases can corroborate cooperative releases.

## Final architecture and authority

The five persistent processes in standalone mode have distinct failure responsibilities.

```mermaid
flowchart TB
  run[memgov-run] -->|starts and reaps| guard[memgov-guard]
  run --> agent[memgov-agent]
  run --> sup[memgov-supervisor]
  guard -->|spawns, probes, recovers| core["memgov at /dev/memgov"]
  sup <-->|mgp/1 on AF_UNIX| agent
  agent <-->|stream and fenced devctl| core
  app[application with libmemgov] <-->|requests, pulses, reports| core
  core -->|prlimit and triggers| os[procnto]
  studio[optional Studio] <-->|SSH and memgovctl| core
```

* **Fast path.** One dispatch thread owns process state, headroom accounting, grants, pressure levels, installed rules, leases and the limit journal. The 500 ms default sampling tick supplements process and memory events. The SDK is a header. `memgovctl` and the PCI identification helper are on-demand clients. No optimizer, network exchange or provider call is needed for a local decision.
* **Control.** The local supervisor uses a C grid solver, forecasting and candidate rules. It sends the lease epoch over the socket. The agent keeps the nonce on target. The core checks the token against its live lease. A stale or partial token cannot become a local rules update after release. A retry checks canonical content against the live set, including mode, without resetting counters. Empty sets retain their version. Takeover refreshes the persisted snapshot before reconciliation. See [protocol and upgrade notes](protocol.md).
* **Host.** The Studio optimizer uses HiGHS on the host. Its usual `memgovctl` path is a separate legacy writer with no fencing token. A live fenced lease blocks legacy control. Use `--no-optimizer` for observation during standalone operation. Avoid competing legacy writers. The optional live batch checks sample age, governor identity, expected tiers and cap preconditions. Each accepted batch consumes one rate-limit slot. Validation precedes application, but separate kernel writes are not an atomic transaction.
* **Fallback.** Lease loss reclassifies remote class overrides, restores configured tiers and removes remote caps for up to all 256 tracked PIDs. A tighter legacy cap used to replace a local freeze, allowing fallback to remove it. The controller can no longer take over local leak or pressure caps. Installed rules remain active without the supervisor. The launcher reports degraded service after an agent or supervisor exit. Restart the stack to recover those helpers. A silent link can reconnect in place.
* **Recovery.** A unique QNX name serializes participating owners. A second guard cannot clear limits before proving ownership. A failed configured journal write stops enforcement, rejects the triggering devctl and attempts to restore existing limits. Unreadable or unresolved recovery starts in observation mode, which fails standalone readiness. Inspect the logs and retained journal. Using `-s ''` explicitly disables journaling. The guard alone may retain tiers after restart exhaustion. The launcher additionally shuts down and attempts recovery after ten seconds of governor unavailability.

## Native QNX mechanisms checked

The references below describe SDP 8.0. Installation evidence comes from the local `target/qnx/x86_64` tree, QNX headers and cross-linker. Runtime evidence comes from `uname -a`, `pidin info`, `pidin mem`, program and library lookups, and the tests on the physical target.

| Mechanism | Evidence and decision |
|---|---|
| [Resource managers](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/r/resmgr_attach.html) and [name registration](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/n/name_attach.html) | The core claims `memgov-owner` on its existing dispatch handle before publishing the device. Competing startup was tested. No lock file or new service is needed. |
| [Scheduling](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/pthread_setschedparam.html), [channel priorities](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html) and [IPC timeouts](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/t/timertimeout.html) | Observed governor priority 21 RR and helpers at 10 RR. Fixed priority disables message priority inheritance. A separate watchdog covers stuck probes. Synchronous filesystem writes, queueing, scheduling and /proc access still affect latency. |
| [Value triggers](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/procmgr_value_notify_add.html), [events](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/m/msgdeliverevent.html) and [prlimit](https://qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/p/prlimit.html) | Tested leak containment, harder pre-existing limits, cooperative reclaim and grant expiry or return. FREEMEM gates allocations according to system usage. DATA covers private anonymous non-stack mappings. AS is an additional address-space constraint. None evicts existing pages. Reclaim credit is capped by both acknowledgment and observed private drop. |
| [Abilities](https://qnx.com/developers/docs/8.0/com.qnx.doc.security.system/topic/manual/abilities_reference.html) and [security policy](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/s/secpol.html) | The SDP has security tooling. Neither `secpolmonitor` on PATH nor `/proc/boot/secpol.bin` was found on this image. The non-root governor test actually limited a root process. Standalone still runs as root. Device status is readable by ordinary users. Control checks effective UID. Socket and data-directory permissions protect the local protocol. No production security policy was validated. |
| [SLM](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/s/slm.html), [HAM](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/h/ham.html) and [QPLMS](https://qnx.com/developers/docs/8.0/com.qnx.doc.plms/topic/plms_overview.html) | Found `usr/sbin/slm`, `usr/sbin/plms`, `plmsctrl` and `libplms` in the SDP. HAM documentation was present, with no corresponding executable or client library found. No launcher was on the target PATH or running. SLM offers dependency and restart management, HAM process monitoring, and QPLMS dependency launch and watchdogs. None was configured or benchmarked here. Journal validation and restoration would still require project logic. |

## Reproduction

Use an idle, dedicated test target with root key-based SSH, the `qnxuser` account, pipe, io-sock, libsocket and the prerequisites in [standalone](standalone.md). Replace the SSH alias below. Test deployment writes under `/data/home/root/memgov` and puts the standalone fixtures under `runtime-test`. Fault injection deliberately stops and kills test processes. Keep unrelated workloads off this target.

```powershell
$target = 'qnx-amd'
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build-host.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests/test_deploy.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build-qnx.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-memgov.ps1 -NoBuild -HostAddress $target
ssh "root@$target" 'cd /data/home/root/memgov/runtime-test && sh measure-runtime.sh'
scp scripts/target/measure-core.sh "root@${target}:/data/home/root/memgov/"
ssh "root@$target" 'cd /data/home/root/memgov && sh measure-core.sh'
ssh "root@$target" 'cd /data/home/root/memgov/runtime-test && ./memgov-run-test --solver-only'
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/deploy.ps1 -Standalone -HostAddress $target
ssh -t "root@$target" 'cd /data/home/root/memgov && ./memgov-run'
```

Check each exit status. In another terminal run `ssh "root@$target" 'cd /data/home/root/memgov && ./memgovctl status'`. Stop with Ctrl+C. A full demo deployment uses `scripts/deploy.ps1` without `-Standalone`. Both preserve existing supervisor settings. Compare the shipped `.dist` before adopting new defaults. The launcher overrides the link even with an older config. A manually started supervisor using an old local command needs `link=unix:/data/home/root/memgov/agent.sock` for the direct path.

For a baseline comparison use a separate checkout of `272e060`, build and run its tests there, then copy just this revision's `measure-runtime.sh`, `memgov-status-bench` and `cluster` into its target `runtime-test` directory. Mark the binaries executable. Run the same measurement command before redeploying the revised stack. The status ABI is unchanged. Each measurement uses a new private directory and keeps its logs.
