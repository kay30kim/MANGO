# Latency A/B benchmark on a QNX target

This test answers one question: does running under MANGO make cache requests slower? It runs one
60 fps renderer and three cache services together, first with MANGO **OFF** and then **ON**, and
compares the request p99, the renderer's missed frames, the cache hits and the free RAM.

## Run it

From the repository root on Windows (QNX SDP 8.0 installed, an idle QNX target, root SSH):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\test-latency.ps1 -HostAddress <target>
```

`-HostAddress` can be omitted when `MEMGOV_TARGET` or `qnx.local.json` names the target, the same as for
the other scripts (`scripts\target.ps1 start` prints the settings for a QEMU guest). The default is
3 trials of 30 s, about 5 minutes. Output goes to the console and to `.build\latency\<timestamp>\`
(`summary.md` and the raw `raw.txt`). The exit code is 0 when the test passes and 1 when it fails.

| Option | Default | Meaning |
|---|---:|---|
| `-Trials` | 3 | OFF/ON pairs. The order alternates every trial. |
| `-Seconds` | 30 | Load time per run. One request every 20 ms per cache. |
| `-CacheMiB`, `-Keys`, `-BlockKiB` | 16, 64, 256 | Cache size, distinct keys and block size of each cache service |
| `-MaxP99Percent` | 25 | Largest accepted rise of the mean p99 with MANGO ON |
| `-NoBuild` | off | Reuse `.build\qnx`. Rebuild after any source change: a stale `mango` makes the test refuse to start. |
| `-Arch` | x86_64 | `aarch64le` for an Arm target |

## How a test gets from your PC to QNX

This is the path every target test in the repository follows:

1. **Build** on Windows with the QNX SDP: `scripts\build-qnx.ps1 -Target <programs>` calls `qcc` and
   writes static QNX binaries to `.build\qnx\`.
2. **Copy** with `scp` to a directory on the target. This test uses `/data/home/root/memgov/latency-test`.
   The helpers `Invoke-Vm` and `Copy-ToVm` in `scripts\vm-common.ps1` add the SSH options, a QEMU guest's
   `MEMGOV_SSH_CONFIG` and the target address.
3. **Run** over `ssh` as root. The target-side script, `scripts\target\latency-ab.sh`, is copied with LF line
   endings and prints one machine-readable line per result.
4. **Collect** the lines in PowerShell, compute the table and decide pass or fail.

To do the same by hand:

```powershell
powershell -File scripts\build-qnx.ps1 -Target mango,mango-rm,mangoctl,mango-identify,mango-guard,mango-agent,mango-supervisor,memory_workload,cluster
scp .build\qnx\* config\memgov-standalone.conf config\memgov-supervisor.conf scripts\target\latency-ab.sh root@<target>:/data/home/root/memgov/latency-test/
ssh root@<target> "cd /data/home/root/memgov/latency-test && chmod 755 * && ./latency-ab.sh 3 30 16777216 64 262144"
```

`latency-ab.sh <trials> <seconds> <cache-bytes> <keys> <block-bytes>` is the whole benchmark. Its output
protocol (`LAT`, `FRM`, `RAM`) is described at the top of the script.

## What runs

- `cluster --fps 60 --frame-mib 1`: the critical renderer.
- `memory_workload`, `map-tiles` and `media-thumbs`: three names for one binary (hard links). Each serves
  random keys from a bounded cache with its own seed.
- OFF: the programs run alone, with no governor and no `--memgov`.
- ON: `mango -c config/memgov-standalone.conf` starts MANGO under the guard, with the agent and the
  local supervisor, and the caches use `--memgov --live-cache`. The policy limits the three caches to
  12, 16 and 16 MiB, so with the default 16 MiB caches MANGO shrinks them on purpose.

## Pass criteria

The test fails when any of these is true:

- A cache service does not complete, or an ON run does not connect to memgov.
- The renderer is missing frames, and ON misses more than OFF.
- The mean p99 with MANGO ON is more than `-MaxP99Percent` above the OFF mean, for any service or overall.

Cache hits and RAM are reported but do not decide the result. MANGO shrinks the caches to save RAM, so a
lower hit count is expected.

## Reading the result

The p99 of one service varies by about ±20 µs between runs on the AMD laptop, and one short trial can show
a double-digit percentage change in either direction. Judge the table together with the spread line under
it: if the OFF and ON ranges overlap, the difference is noise. Use at least 3 trials of 30 s before drawing
conclusions. The default threshold of 25 % is a regression guard, not a performance claim.

## Recorded results

Two runs on the AMD laptop, each 3 alternating trials of 30 s with the default settings. Both passed. The
table gives the mean request p99 in µs.

| Service | Run 1 OFF | Run 1 ON | Run 2 OFF | Run 2 ON |
|---|---:|---:|---:|---:|
| `memory_workload` | 552.6 | 545.8 | 569.9 | 558.2 |
| `map-tiles` | 587.6 | 558.2 | 564.1 | 561.5 |
| `media-thumbs` | 572.3 | 524.1 | 562.2 | 545.2 |
| **All three** | **570.8** | **542.7** | **565.4** | **555.0** |
| Change | -4.9% | | -1.9% | |

Run 1 was recorded on December 15 at revision `10d2542`. Run 2 was recorded the same day, after the MANGO rename
and the Host and Studio split (`565daf4`). In run 2 the p99 ranges were OFF 547-587 µs and ON 534-586 µs over
9 values each, so they overlap and the difference is noise. Neither condition missed a renderer frame (OFF
averaged 0.3 late frames per trial, ON 0.0). MANGO ON trimmed the caches to 9.8-13.5 MiB, which cost 1.0-4.5% of
the hits and 5.5 MiB less free RAM consumed.

## Why latency can rise under MANGO

The cause is in the cache code, not in the governor's IPC. The cache polls MANGO outside the timed
request. A smaller cache has more misses, and a miss evicts the oldest entry, maps a fresh block and fills
it. With MANGO active, `run_request` also trims idle pool blocks after every request
([`memory_workload.c`](../src/workloads/memory_workload.c), [`bounded_cache.h`](../src/workloads/bounded_cache.h)).
The effect grows with the shortfall between the cache a service wants and the limit MANGO grants.
