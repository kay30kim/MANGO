# QNX 8 submission review

## Starting point and execution plan (14 December 2026)

Baseline commit `272e060` on Windows with SDP 8.0, MinGW-w64 and CMake. Preserve the existing uncommitted documentation separately. The unmodified host build passed ten C suites and 72 Studio cases. The rebuilt integration binary passed 65 checks on the SSH target (QNX 8.0.0 x86_64, AMD, 7122 MiB reported). Finish the standalone and advisor suites before changing or redeploying code. The historical count of 217 is a comparison point.

1. Capture the standalone process tree, memory counters and cluster frame results on the idle target with the original binaries. Repeat with the same configuration after changes.
2. Keep the single-dispatch resource manager as the sole enforcement and admission authority. Protect configured caps, reject stale rule writes at the point of use and exercise real devctls. Audit journal failures and duplicate owners before permitting changes to other processes' soft limits.
3. Remove the local shell/pipe relay. Connect the QNX supervisor directly to the agent's private Unix socket using the same protocol. Keep SSH bridging for remote controllers. Test a stopped agent, lease expiry, continuing enforcement, reconnection and shutdown.
4. Rebuild and repeat host and bare-metal regression suites. Check both QNX build paths, document measured results and limits, and commit verified increments locally.

## Boundary decisions

* Keep discovery, persistence of learned knowledge, bounded client queues and external sessions in the agent. The supervisor fits models, runs the local solver and may run slow external advisors. Merging the two would tie observer availability and lease handling to advisor crashes and lose the ability to move the supervisor off target. Neither belongs in the synchronous allocation control path.
* Keep the foreground launcher. It owns process groups, verifies readiness and ownership, handles a dead guard and unwinds partial starts. A one-shot shell would need another service manager to take those duties. The guard independently detects a stuck dispatch loop or stalled sequence and handles limit recovery and restart exhaustion.
* The installed x86_64 SDP has SLM and PLMS. Neither launcher nor HAM was found in the running image. Adding a second restart authority would complicate limit recovery. A future image can assign launch dependencies to one native manager after testing journal handoff, hang detection and restart limits.
* Preserve the portable policy engine, SDK and optional host HiGHS optimizer. Avoid new core dependencies. Allocation thresholds, grants and model predictions are not physical reservations. Only measured private-memory decreases can corroborate cooperative releases.
