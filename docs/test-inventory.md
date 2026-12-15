# Test inventory and timings

Measured December 13, 2026. The host, target and scenario battery count different things. A suite can contain dozens of assertions, and some target checks exercise code also tested on Windows.

| Runner | Coverage | Time | Basis |
|---|---|---:|---|
| [Windows host](#windows-host) | 10 C executables and 72 cases in one Studio executable | 19.21 s | Measured, binaries already built |
| [QNX target](#qnx-target) | 65 integration + 99 standalone + 53 advisor checks | 3 min 34 s | Recorded on AMD hardware, including SSH and test setup |
| [Scenario battery](#scenario-battery) | 10 scenarios, 15 runs | 13 min 35 s | Configured workload time before setup and teardown |
| [Latency A/B](#latency-ab) | 3 OFF/ON trial pairs of one renderer and three caches | about 5 min | Recorded on AMD hardware, December 15, including SSH and setup |
| [Delivery van](sdv-experiment.md) | 6 stops per drive, 17 archived drives | 8 min per drive | Configured workload time before setup and teardown |

## Windows host

Run from the repository root with MinGW-w64 and CMake. [build-host.ps1](../scripts/build-host.ps1) builds the programs and runs all 11 executables. Its first build also downloads HiGHS. Elapsed times below are from a single sequential run of the test binaries, including process startup and excluding compilation. They are observations, not time limits.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-host.ps1
```

| Executable | What it checks | Elapsed |
|---|---|---:|
| [`memgov_policy_test`](../tests/memgov_policy_test.c) | Policy parsing, pressure levels, leak detection, caps, grants, verified reclaim and journal recovery | 0.032 s |
| [`memgov_rules_test`](../tests/memgov_rules_test.c) | Rule parsing, shadow evaluation, activation, demotion and ruleset integrity | 0.017 s |
| [`memgov_agent_test`](../tests/memgov_agent_test.c) | Message parsing, knowledge base integrity and incident investigation | 0.036 s |
| [`memgov_platform_test`](../tests/memgov_platform_test.c) | Target identification against recorded hardware and emulator probes | 0.030 s |
| [`memgov_ai_modes_test`](../tests/memgov_ai_modes_test.c) | Runs the supervisor in four AI modes with replayed answers and a mock agent | 9.837 s |
| [`memgov_solver_test`](../tests/memgov_solver_test.c) | Grid solver decisions against reference cases (92 checks) | 0.072 s |
| [`memgov_advisor_test`](../tests/memgov_advisor_test.c) | Provider configuration, requests and reply validation (41 checks on Windows) | 0.034 s |
| [`bounded_cache_test`](../tests/bounded_cache.c) | Cache hits, eviction, capacity changes and allocation failures | 0.117 s |
| [`buffer_pool_test`](../tests/buffer_pool.c) | Pool bounds, overflow, allocation and reuse | 0.037 s |
| [`workload_telemetry_test`](../tests/workload_telemetry.c) | Service percentiles, recent samples and failed requests | 0.149 s |
| [`studio_test`](../host/memgov-studio/tests/studio_test.cpp) | Planning, controller failures, live control, recording and evidence replay (72 cases) | 8.846 s |

### Studio case timings

Each row below comes from a **separate invocation** using the case name as a filter. The names describe the behavior under test. Each invocation reported one pass and zero failures. Process startup and machine load affect short tests. Use the single-process time above for the full suite.

```powershell
.build\studio\studio_test.exe
.build\studio\studio_test.exe sdv_report_reproduces_the_archived_summary
```

| # | Case filter | Elapsed |
|---:|---|---:|
| 1 | `quiet_system_relaxes_tiers_to_their_maximum` | 36 ms |
| 2 | `growing_background_process_is_contained_to_keep_the_reserve` | 27 ms |
| 3 | `recurring_normal_peak_lowers_the_normal_tier_when_background_holds_a_lot` | 63 ms |
| 4 | `freezes_come_first_then_tightening_then_relaxing_then_removals` | 19 ms |
| 5 | `critical_demand_is_never_traded_away` | 17 ms |
| 6 | `guards_reject_protected_critical_out_of_bounds_rule_caps_and_repeats` | 19 ms |
| 7 | `a_cache_fill_is_not_a_trend_but_a_leak_is` | 15 ms |
| 8 | `a_process_held_at_its_cap_keeps_its_trend` | 13 ms |
| 9 | `plans_and_models_round_trip_through_json` | 10 ms |
| 10 | `observe_parses_memgov_samples` | 24 ms |
| 11 | `cap_below_current_never_fabricates_instant_reclaim` | 62 ms |
| 12 | `failures_walk_down_one_level_at_a_time` | 24 ms |
| 13 | `probes_climb_back_one_level_and_back_off_when_they_fail` | 25 ms |
| 14 | `without_an_advisor_the_solver_is_the_top` | 22 ms |
| 15 | `deadline_turns_hangs_exceptions_and_errors_into_reasons` | 448 ms |
| 16 | `hung_planners_cannot_pile_up_threads` | 341 ms |
| 17 | `adapter_errors_are_safe_and_malformed_plans_cannot_be_truncated` | 13 ms |
| 18 | `validation_refuses_what_planners_may_not_touch` | 11 ms |
| 19 | `observation_message_carries_models_and_weights` | 23 ms |
| 20 | `hedge_shifts_weight_away_from_overshooting_linear_expert` | 14 ms |
| 21 | `system_drawdown_detects_unmodeled_shm_drain` | 13 ms |
| 22 | `profile_bank_records_oscillation_drops_and_peaks` | 12 ms |
| 23 | `ml_propose_returns_valid_plan_and_explanation` | 12 ms |
| 24 | `openai_contract_accepts_the_studio_observation_and_rejects_unsafe_plans` | 13 ms |
| 25 | `api_advisor_speaks_chat_completions_and_responses_to_any_endpoint` | 133 ms |
| 26 | `quiet_system_changes_nothing_but_loosens_tiers` | 17 ms |
| 27 | `a_leak_gets_a_budget_and_the_reserve_holds` | 21 ms |
| 28 | `milp_is_never_worse_than_the_grid_it_starts_from` | 59 ms |
| 29 | `a_leak_held_at_its_budget_keeps_the_budget` | 23 ms |
| 30 | `never_caps_critical_or_rule_capped_processes` | 11 ms |
| 31 | `milp_objective_tracks_the_simulation` | 42 ms |
| 32 | `forty_processes_solve_within_the_time_limit_and_never_lose_to_the_warm_start` | 796 ms |
| 33 | `milp_never_loses_to_the_grid_on_the_preloaded_cases` | 1474 ms |
| 34 | `preloaded_cases_score_as_archived` | 1441 ms |
| 35 | `explicit_request_is_gated_and_never_automatically_queued` | 21 ms |
| 36 | `legacy_scenarios_cannot_trigger_a_paid_request` | 40 ms |
| 37 | `pid_reuse_and_stale_health_block_a_new_request` | 83 ms |
| 38 | `confirmation_requires_new_matching_sample_and_reply_in_either_order` | 104 ms |
| 39 | `unhealthy_trial_releases_lease_and_stops_planning` | 21 ms |
| 40 | `replacing_a_trial_requires_explicit_policy_withdrawal` | 18 ms |
| 41 | `cheaper_forecast_cannot_trade_away_class_service` | 19 ms |
| 42 | `ties_and_tiny_forecast_changes_are_rejected` | 9 ms |
| 43 | `identity_includes_start_time_and_ownership` | 32 ms |
| 44 | `atomic_plan_keeps_identity_and_rejects_rule_caps_or_underflow` | 26 ms |
| 45 | `ssh_keeps_port_identity_and_pinned_host_file_as_arguments` | 38 ms |
| 46 | `external_command_preserves_spaces_and_stays_off_the_probe_ladder` | 32 ms |
| 47 | `paid_actions_require_same_origin_and_json` | 16 ms |
| 48 | `utc_stamp_matches_known_dates` | 13 ms |
| 49 | `records_stream_and_exact_csv` | 20 ms |
| 50 | `keeps_exact_lines_and_pages_by_index` | 30 ms |
| 51 | `nearest_rank_percentiles` | 11 ms |
| 52 | `platform_comes_from_memgov_and_legacy_sessions_read_not_recorded` | 23 ms |
| 53 | `reaction_latency_counts_only_kernel_triggers_and_cpu_adds_up_each_lifetime` | 19 ms |
| 54 | `forecast_error_compares_the_prediction_with_the_window_that_followed` | 57 ms |
| 55 | `incomplete_or_contradictory_counters_cannot_be_scored` | 36 ms |
| 56 | `recorded_cockpit_and_controller_restart_match_the_workload` | 84 ms |
| 57 | `services_and_the_reclaim_ledger_are_read_and_checked` | 23 ms |
| 58 | `private_ratio_needs_equal_work_and_independent_pid_samples_inside_each_hold` | 25 ms |
| 59 | `adaptive_arm_reports_its_limit_and_rejects_impossible_buffers` | 16 ms |
| 60 | `embedded_battery_parses_and_every_scenario_is_complete` | 16 ms |
| 61 | `ram_scaling_keeps_the_reference_vm_unchanged_and_scales_marked_sizes` | 21 ms |
| 62 | `lookup_and_evaluate_follow_dotted_paths` | 18 ms |
| 63 | `workload_commands_detach_and_substitute_seconds` | 31 ms |
| 64 | `a_green_counter_requires_the_right_mode_workload_and_duration` | 27 ms |
| 65 | `rejudges_every_archived_scenario_from_raw_evidence` | 314 ms |
| 66 | `runs_every_mode_once_per_round_and_balances_start_position` | 39 ms |
| 67 | `pairs_within_scenario_and_round_even_after_failed_expectations` | 15 ms |
| 68 | `lower_is_better_metrics_give_a_reduction_factor_and_a_criterion` | 30 ms |
| 69 | `lowest_proven_capacity_and_saving_with_errors_kept_apart` | 81 ms |
| 70 | `sdv_report_reproduces_the_archived_summary` | 190 ms |
| 71 | `evidence_arithmetic_matches_python` | 30 ms |
| 72 | `verify_evidence_replays_an_archived_campaign` | 815 ms |

## QNX target

The December 13 run on the AMD laptop (revision `272e060`) started at 03:09:45 and finished at 03:13:19 with exit code 0. It used prebuilt binaries. The log has timestamps for the entire command only, so individual target durations are unavailable.

| Suite | Passed | Scope |
|---|---:|---|
| [Integration](../tests/memgov_integration_test.c) | 65/65 | Kernel limits, recovery, leases, admission, reclaim, privileges and platform probes |
| [Standalone](../tests/memgov_run_test.c) | 99/99 | Startup, managed workloads, supervisor recovery, solver and provider modes, shutdown and cleanup |
| [Advisor](../tests/memgov_advisor_test.c) | 53/53 | Provider contract plus QNX worker timeouts, cancellation and mocked API exchanges |

Use a dedicated test target with SSH access and stop any existing memgov runtime first. The script deploys test programs and exercises process failures. Omit `-NoBuild` to rebuild. The earlier [Arm64 run](sessions/qemu-aarch64/) used the 48-check integration suite.

```powershell
scripts\test-memgov.ps1 -HostAddress <target> -NoBuild
```

<details>
<summary>All 217 passing checks in execution order, transcribed from the target log</summary>


**engine unit tests on the target**

1. policy engine tests pass on QNX

**start**

2. /dev/memgov is registered
3. status is valid JSON with exact totals
4. cat /dev/memgov shows a status table
5. qnxuser cannot run root-only memgovctl from root home (expected: permission denied)

**leak containment (media-indexer leaks 20 MiB/s as qnxuser)**

6. leak detected and frozen (cap decision applied)
7. frozen leaker stops growing
8. frozen leaker sees failed allocations

**guards**

9. protected process (sshd) is refused
10. promotion to critical is refused
11. dry-run request is accepted but not applied
12. out-of-bounds tier is clamped to the class minimum
13. third change within one second hits the rate limit
14. any user can read the status

**host link loss is harmless**

15. memgov keeps sampling without any host connected

**stop restores limits**

16. memgov exits cleanly and restores limits
17. /dev/memgov is gone
18. released leaker can allocate again

**control lease (fallback when the host controller stops)**

19. lease is granted and the controller can change a tier
20. expired lease: memgov puts the tier back and counts a fallback
21. released lease: memgov removes the remote cap at once

**crash recovery (memgov killed with limits in force)**

22. memgov keeps a journal with the limits in force
23. a SIGKILLed memgov leaves the state file behind
24. the next memgov clears the stale limits before it starts

**memgov-guard (memgov hangs or dies)**

25. guard detects a hung memgov (SIGSTOP) and restarts it
26. guard restarts a killed memgov (SIGKILL)
27. stopping the guard stops memgov cleanly

**budgets and DCMD_MEMGOV_POLICY**

28. a budget-aware process learns its 2 MiB budget from memgov
29. it sizes its buffer to fit and still verifies the whole image
30. without memgov the same program buffers the whole image (no budget, same CRC)

**limit ownership: original limits, process identity, torn journal**

31. test processes start with their own soft data limits (400 MiB, 32 MiB) and a readable start time
32. the 64 MiB budget caps the process that had 400 MiB (minus the .bss/stack gap)
33. a stricter limit the process already had (32 MiB) is kept, not loosened to the budget
34. a clean stop puts back the original 400 MiB (not unlimited) and the original tier
35. and leaves the stricter 32 MiB limit as it was
36. a killed memgov leaves its 64 MiB cap behind
37. the next memgov restores the original 400 MiB from the journal
38. memgov-guard restores the journaled originals of a killed memgov
39. stopping the guard leaves the original 400 MiB
40. a journal entry with another start time is not touched (PID reuse)
41. the same entry with the right start time is restored (to the journaled 100 MiB original)
42. a torn journal is reported unreadable and nothing is touched

**admission and verified reclaim (DCMD_MEMGOV_REQUEST, MEMGOV_EVENT_RECLAIM)**

43. a request beyond the headroom makes memgov ask the idle service for memory
44. the release is verified: credited = min(acknowledged, private-memory drop) > 0
45. the request is granted after the verified release, above the reserve
46. the grant raises the 16 MiB budget for the busy phase
47. the service gives the grant back after its busy phase and is back under its budget
48. the requester did all its work with the full working set

**target unit tests, platform, hardening and shm orphan detection**

49. learned-rule engine tests pass on QNX
50. agent investigator & KB tests pass on QNX
51. memgov-identify classifies the live QNX target platform
52. io_unblock replies EINTR immediately when a blocked stream reader is signaled
53. memgovctl fault resume-memgov unfreezes a SIGSTOPd memgov without opening /dev/memgov
54. expired-lease takeover reverts old remote tier before granting the new lease
55. memgov-agent detects an unmapped /dev/shmem orphan via DCMD_PROC_MAPINFO
56. memgov dispatch channel uses _NTO_CHF_FIXED_PRIORITY (no priority inversion)
57. memgov locks unused root abilities via QNX procmgr_ability()

**least privilege: memgov as qnxuser governs a root process (procmgr_ability allowlist)**

58. memgov -u runs as uid 1000 with the locked non-root ability allowlist
59. as uid 1000 it still freezes a leaking root process (RLIMIT_PEER) and journals it
60. the leak freeze also caps RLIMIT_AS (thread stacks, shared memory) and journals it
61. the RLIMIT_DATA value leaves out what PRIVATE_MEM counts but RLIMIT_DATA does not (data_gap)
62. the frozen root leaker stops growing
63. a clean stop as uid 1000 restores DATA, FREEMEM and AS on the root process

**memgov-guard gives up: the static RLIMIT_FREEMEM tiers stay (layer 1 keeps protecting)**

64. after giving up the guard keeps the tiers and lifts only the per-process caps
65. a memgov started later still restores the kept tiers from the journal

**memgov-run-test**

66. help without starting services
67. invalid CLI rejected
68. missing configuration leaves no controller
69. offline local startup, including quoted data path
70. memgov is responding
71. launcher registration is visible while running
72. duplicate launcher rejected across data directories
73. duplicate start leaves running controller intact
74. real managed workload completes
75. workload follows memgov and preserves results
76. local policy reduces the requested cache capacity
77. guard restarts killed memgov and local supervisor reconnects
78. launcher exits with expected status
79. memgov resource removed after stop
80. no owned services left running
81. owned agent socket removed
82. knowledge survives shutdown
83. capture original data limit
84. restart with existing knowledge directory
85. local policy enforces a real process memory limit
86. inject supervisor crash
87. supervisor failure keeps memgov's basic policy running
88. launcher exits with expected status
89. memgov resource removed after stop
90. no owned services left running
91. owned agent socket removed
92. shutdown restores the exact original memory limit
93. partial startup failure cleans up memgov
94. partial startup failure cleans up agent socket
95. start after failed startup
96. inject guard crash
97. dead guard does not leave an orphan memgov
98. guard crash cleanup restores process limits
99. start after guard crash
100. inject agent crash
101. agent failure keeps memgov's basic policy running
102. launcher exits with expected status
103. memgov resource removed after stop
104. no owned services left running
105. owned agent socket removed
106. start a separately owned memgov
107. launcher refuses to take over a separately owned memgov
108. separate owner can still stop its memgov
109. existing socket path is preserved
110. standalone starts with the configured advisor provider
111. real grant denial triggers advisor incident analysis
112. configured advisor produces the expected result or fallback
113. local control and lease renewal continue while the advisor waits
114. validated AI proposal reaches QNX in shadow mode
115. launcher exits with expected status
116. memgov resource removed after stop
117. no owned services left running
118. owned agent socket removed
119. standalone starts with the configured advisor provider
120. real grant denial triggers advisor incident analysis
121. configured advisor produces the expected result or fallback
122. local control and lease renewal continue while the advisor waits
123. launcher exits with expected status
124. memgov resource removed after stop
125. no owned services left running
126. owned agent socket removed
127. standalone starts with the configured advisor provider
128. real grant denial triggers advisor incident analysis
129. configured advisor produces the expected result or fallback
130. local control and lease renewal continue while the advisor waits
131. launcher exits with expected status
132. memgov resource removed after stop
133. no owned services left running
134. owned agent socket removed
135. standalone starts with the configured advisor provider
136. real grant denial triggers advisor incident analysis
137. configured advisor produces the expected result or fallback
138. local control and lease renewal continue while the advisor waits
139. launcher exits with expected status
140. memgov resource removed after stop
141. no owned services left running
142. owned agent socket removed
143. advisor runs restore the original process memory limit
144. capture limit before C solver test
145. standalone C solver starts without the studio or an advisor
146. C solver contains real growth through the agent and QNX RLIMIT_DATA
147. solver computation keeps lease renewal running
148. fenced test controller preempts the solver
149. preemption removes solver caps
150. read fresh command timestamp
151. cap command rejects an old fencing token
152. cap command rejects stale telemetry
153. cap command rejects reused process identity
154. cap command rejects a changed executable
155. cap command rejects a changed policy
156. cap command rejects a limit below current usage
157. cap command leaves protected or unmanaged services alone
158. fresh fenced command enforces the requested cap
159. test controller releases its lease
160. lease release restores the exact original limit
161. launcher exits with expected status
162. memgov resource removed after stop
163. no owned services left running
164. owned agent socket removed

**memgov-advisor-test**

165. advisor accepts the bounded response contract
166. invalid advisor document rejected before actions
167. invalid advisor document rejected before actions
168. invalid advisor document rejected before actions
169. invalid advisor document rejected before actions
170. invalid advisor document rejected before actions
171. invalid advisor document rejected before actions
172. invalid advisor document rejected before actions
173. invalid advisor document rejected before actions
174. invalid advisor document rejected before actions
175. invalid advisor document rejected before actions
176. invalid advisor document rejected before actions
177. invalid advisor document rejected before actions
178. invalid advisor document rejected before actions
179. invalid advisor document rejected before actions
180. invalid advisor document rejected before actions
181. invalid advisor document rejected before actions
182. invalid advisor document rejected before actions
183. invalid advisor document rejected before actions
184. incomplete Responses reply rejected
185. Responses refusal rejected
186. Chat Completions answer extracted
187. truncated Chat Completions answer rejected
188. Chat Completions refusal rejected
189. two Chat Completions answers rejected
190. non-text Chat Completions content rejected
191. AI cannot bypass rule grammar or protected targets
192. AI cannot bypass rule grammar or protected targets
193. AI cannot bypass rule grammar or protected targets
194. AI cannot bypass rule grammar or protected targets
195. valid AI rule starts in shadow mode
196. AI rule cannot activate without measured shadow evidence
197. false alarm blocks AI rule promotion
198. AI rule promotes only after its configured evidence checks
199. https endpoints of any provider accepted
200. plain http accepted only to this machine (local model servers)
201. remote http, user info, quotes, newlines and other schemes refused
202. OpenAI's endpoint defaults to the archived campaigns' model
203. another endpoint needs an explicit model
204. missing key named by ai.key_env produces a bounded error
205. API header injection rejected
206. test runs from its directory with a stand-in curl
207. local provider completes a native C exchange
208. unread stdin cannot hang the QNX advisor worker
209. timed-out provider is reaped
210. oversized output rejected
211. provider can recover after timeout
212. asynchronous provider starts independently
213. shutdown cancels and reaps a running provider
214. Responses API exchange with OpenAI's defaults (mocked curl, no network)
215. temporary API request removed
216. Chat Completions exchange with a keyless local server (mocked curl, no network)
217. temporary API request removed after the chat exchange

</details>

## Latency A/B

[`scripts\test-latency.ps1`](../scripts/test-latency.ps1) builds the programs, copies them to the target, runs [`latency-ab.sh`](../scripts/target/latency-ab.sh) there and judges the result. It runs one 60 fps renderer and three cache services, once with memgov OFF and once ON, and fails when a service does not complete, when memgov ON misses more renderer frames than OFF, or when the mean request p99 rises by more than 25 %. The method, options and the way a test reaches QNX are in [latency-benchmark.md](latency-benchmark.md).

```powershell
powershell -ExecutionPolicy Bypass -File scripts\test-latency.ps1 -HostAddress <target>
```

Recorded on the AMD laptop (revision `10d2542`, 3 trials of 30 s, mean per trial), result PASS:

| Service | p99 OFF | p99 ON | Change |
|---|---:|---:|---:|
| `memory_workload` | 552.6 us | 545.8 us | -1.2 % |
| `map-tiles` | 587.6 us | 558.2 us | -5.0 % |
| `media-thumbs` | 572.3 us | 524.1 us | -8.4 % |
| All three | 570.8 us | 542.7 us | -4.9 % |

The p99 ranges overlap (OFF 540-637 us, ON 497-568 us), so the differences are noise. Neither condition missed a renderer frame. memgov ON trimmed the caches to 9.8-13.5 MiB, which cost 0.1-4.5 % of the hits and 5.2 MiB less free RAM consumed.

## Scenario battery

[The manifest](../scenarios/battery.json) sets the duration per mode. [Studio](../host/memgov-studio/src/experiment.cpp) runs both modes for an A/B scenario and each explicit mode once per round. This totals **815 seconds** of workload. Deployment, restarts, recording and evaluation add time. See the [archived results](sessions/baremetal-amd/battery.md) for individual expectations.

| Scenario | What to observe | Modes | Seconds per mode | Total |
|---|---|---|---:|---:|
| `ota-footprint` | Compare private RAM for equal OTA checksums | managed | 10 | 10 s |
| `ota-budget` | Verify the same image under a 2 MiB budget | baseline, managed | 10 | 20 s |
| `cockpit` | Compare cluster allocation failures during a leak and OTA burst | baseline, managed | 60 | 120 s |
| `slow-leak` | Detect growth too slow for the reactive rules alone | rules, managed | 90 | 180 s |
| `bursty-apps` | Allow legitimate bursts without false caps | managed | 60 | 60 s |
| `ota-under-load` | Keep critical workloads running during an update | managed | 50 | 50 s |
| `slow-growth` | Avoid penalizing legitimate growth | managed | 60 | 60 s |
| `shm-gap` | Expose shared mappings missed by private accounting | managed | 45 | 45 s |
| `fallback-drill` | Check controller fallback, recovery and manager restart | managed | 90 | 90 s |
| `ram-contract` | Compare two tile services under the same workload | plain, static, adaptive | 60 | 180 s |

```powershell
scripts\run-battery.ps1 -HostAddress <target> -Open
```

The runner writes the comparison under `sessions\<stamp>-battery\`. Read the [test audit](test-audit.md) for measurement caveats and the [delivery-van archive](sessions/sdv/) for the separate eight-minute experiment.
