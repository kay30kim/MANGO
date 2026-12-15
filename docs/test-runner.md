# General-purpose MANGO test runner

This is an experiment harness, not part of the MANGO runtime or Studio. It complements
`test-memgov.ps1` (functional tests), `run-battery.ps1` (defined scenarios), and
`test-latency.ps1` (the specialized cache benchmark). It deliberately does not
duplicate their workload-specific verification.

## Quick start (Windows host)

From the repository root, on a dedicated idle QNX target with root SSH:

```powershell
scripts\run-test.ps1 -Target qnx-amd.local -MangoMode both -Trials 3 -TestScript scripts/target/test-cluster.sh -TestArgs 10
```

Use `-MangoMode off` for workload-only, `-MangoMode on` for standalone MANGO plus the workload,
or `-MangoMode both` for paired runs. Both alternates the order (OFF/ON, ON/OFF).
The runner detects x86-64 or AArch64 from QNX, uses the existing build script,
and refuses architecture mismatches. Every invocation cross-compiles once into a
fresh suite-specific build directory, including the platform probe. There is no
skip-build option. All trials share the same freshly built and hashed binaries.

### Run several tests in one invocation

```powershell
scripts\run-test.ps1 -Target qnx-amd.local -MangoMode both -Trials 2 `
  -TestScripts scripts/target/test-runtime-mode.sh,scripts/target/test-cluster.sh `
  -TestArgs 10
```

`-TestScripts` is an alias for the array parameter `-TestScript`; one or several
scripts are accepted. The old `-HostAddress` and `-Mode` names remain aliases for
compatibility. Scripts execute sequentially in the supplied order, each with its
own complete OFF/ON experiment and fresh runtime state. For two scripts,
two trials and both modes, the runner executes eight workload invocations.
The union of declared dependencies and optional `-Programs`, the payload, policy and `-TestArgs` are shared by the
suite; the adapters can supply their own defaults or interpret shared arguments.
Use separate invocations if different policies or incompatible arguments are required.
A workload FAIL does not skip subsequent scripts; an infrastructure error aborts
the suite and marks the remaining scripts NOT_RUN.

Use a hostname, IP address, or OpenSSH alias. `-Port` and `-SshConfig` support custom
endpoints; the existing MEMGOV_TARGET and MEMGOV_SSH_CONFIG settings also work.
Host keys must already be trusted; verification is not disabled.

For a private x86-64 QEMU guest:

```powershell
scripts\target.ps1 start -Name ab-test -MemoryMiB 2048 -Cpus 2
scripts\run-test.ps1 -Target memgov-ab-test -SshConfig .build/qemu/ab-test/ssh_config -MangoMode both -TestScript scripts/target/test-cluster.sh
scripts\target.ps1 stop -Name ab-test
```

## Add a workload

Write a trusted, finite QNX shell script. It runs in a new per-trial directory
with the following environment:

| Variable | Meaning |
| --- | --- |
| MANGO_MODE | on or off |
| MANGO_TRIAL | Trial number |
| MANGO_TEST_DIR | Absolute per-trial output directory (also working directory) |
| MANGO_PAYLOAD_DIR | Absolute directory containing the staged binaries and files |
| MANGO_RUNTIME_DIR | Runtime directory, or "-" in a host OFF-only run |

Declare dependencies in each script, for example:

```sh
#!/bin/sh
# @requires: cluster,memory_workload
```

The runner collects and deduplicates all declarations and builds them automatically.
Use `# @requires: none` for shell-only scripts. `-Programs` is optional and adds
extra named build targets rather than replacing declared dependencies.
`-Payload` stages additional files (flat names, no collisions).
`-TestArgs` passes simple tokens; complex arguments belong in the adapter.
The adapter must wait for its children, handle termination, and return nonzero
on failure. It must not start or stop its own governor when using ON/BOTH.
If it needs cooperative cache behavior, select `--memgov` explicitly based on
MANGO_MODE. Otherwise run the exact same command in both conditions.
The included test-cluster.sh checks the final frame counters, not merely the
program's exit code.

The default ON policy and supervisor config are copies of the repository defaults.
Use `-Policy path` and `-SupervisorConfig path` for an application-specific
configuration. The default AI provider is none; supplying a custom config is
an explicit choice. Both conditions use the same staged workload binaries.
Each ON trial has fresh local runtime state; learned history is not carried
between trials. This is standalone MANGO, not host HiGHS.

## Run directly on QNX (without a host runner or Studio)

With an installed MANGO bundle, copy run-test.sh and the workload files to a
writable test directory. Use absolute paths for the workload and its payload.
The runner accepts either the shipped config filenames or policy.conf and
supervisor.conf in the runtime directory.

```sh
cd /data/home/root/my-test
export MANGO_PAYLOAD_DIR="$PWD"
sh ./run-test.sh both 1 /persist/root/mango "$PWD/results-1" sh "$PWD/test-cluster.sh" 10
```

For OFF-only, use "-" as RUNTIME_DIR. No MANGO installation is required.

## Evidence and safety

Host output: `.build/test-runs/<timestamp>-<id>/`. Includes manifest.json
(target, architecture, source state, binary/config/script hashes), suite.csv, runner-001.log (one log per script),
fresh bin/ and payload/ directories, and results/platform.json (independent platform evidence),
and results/001/, results/002/, etc. Each numbered directory has its own results.csv and per-trial logs, sampled free pages, before/after
process and VM snapshots, and ON runtime data/status. The remote workspace is
preserved at /data/home/root/mt-<id> (override the writable parent via -RemoteBase).
Neither the installed governor nor its existing knowledge base is replaced.

The target runner uses a root-home directory lock (override MANGO_TEST_LOCK
only if necessary; all runner instances must use the same lock on a target),
checks for an existing governor and known benchmark processes, and signals only
its own child processes. It aborts on startup, lifecycle or cleanup errors.
Other tools do not necessarily honor this lock: use a dedicated target and
coordinate with collaborators. A forced kill or abrupt machine failure can
leave a stale lock; inspect running processes and runtime state before removal.
The runner has no forced workload timeout or process-tree sandbox. The adapter
must be finite, cooperative and responsible for any descendants. A test that
hangs needs operator intervention. Do not use untrusted workload scripts.

The CSV PASS means the workload adapter returned zero and the runtime
lifecycle completed; it does not prove latency, memory savings or equivalence.
The RAM sampler adds some overhead. Use workload-level monotonic timestamps,
matched capacity, repeated trials and optional separate QNX kernel tracing
for performance claims. QNX native tracelogger and Momentics System Profiler
are complementary, not dependencies.
