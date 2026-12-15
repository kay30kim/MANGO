# Test inventory and timings

Measured December 15, 2026. The host, target and scenario battery count different things. A suite can contain dozens of assertions, and some target checks exercise code also tested on Windows.

| Runner | Coverage | Time | Basis |
|---|---|---:|---|
| [Windows host](#windows-host) | 10 C executables and 73 cases in one Studio executable | 19.16 s | Measured, binaries already built |
| [QNX target](#qnx-target) | 83 integration + 126 standalone + 74 advisor + 472 session checks | 4 min 30 s | Recorded on AMD hardware, December 15, including SSH, build-free copy and test setup |
| [Scenario battery](#scenario-battery) | 10 scenarios, 15 runs | 18 min 53 s | Elapsed on AMD hardware, December 15, prebuilt binaries, including deploy, restarts and recording (815 s is workload time) |
| [Latency A/B](#latency-ab) | 3 OFF/ON trial pairs of one renderer and three caches | 3 min 42 s | Recorded on AMD hardware, December 15, prebuilt binaries, including SSH and setup |
| [Reactive uploads](#reactive-uploads) | Reactive MANGO must complete 6/6 uploads on seeds 7 and 99 | about 10 min per drive | Recorded on AMD hardware, December 15, including setup |
| [Delivery van](sdv-experiment.md) | 6 stops per drive, 22 archived drives | 8 min per drive | Configured workload time before setup and teardown |

## Windows host

Run from the repository root with MinGW-w64 and CMake. [build-host.ps1](../scripts/build-host.ps1) builds the programs and runs all 11 executables. Its first build also downloads HiGHS. Elapsed times below are from a single sequential run of the test binaries, including process startup and excluding compilation. They are observations, not time limits.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build-host.ps1
```

| Executable | What it checks | Elapsed |
|---|---|---:|
| [`memgov_policy_test`](../tests/memgov_policy_test.c) | Policy parsing, pressure levels, leak detection, caps, grants, verified reclaim and journal recovery | 0.015 s |
| [`memgov_rules_test`](../tests/memgov_rules_test.c) | Rule parsing, shadow evaluation, activation, demotion and ruleset integrity | 0.016 s |
| [`memgov_agent_test`](../tests/memgov_agent_test.c) | Message parsing, knowledge base integrity and incident investigation | 0.024 s |
| [`memgov_platform_test`](../tests/memgov_platform_test.c) | Target identification against recorded hardware and emulator probes | 0.022 s |
| [`memgov_ai_modes_test`](../tests/memgov_ai_modes_test.c) | Runs the supervisor in four AI modes with replayed answers and a mock agent | 8.720 s |
| [`memgov_solver_test`](../tests/memgov_solver_test.c) | Grid solver decisions against reference cases (96 checks) | 0.016 s |
| [`memgov_advisor_test`](../tests/memgov_advisor_test.c) | Provider configuration, requests and reply validation (62 checks on Windows) | 0.079 s |
| [`bounded_cache_test`](../tests/bounded_cache.c) | Cache hits, eviction, capacity changes and allocation failures | 0.016 s |
| [`buffer_pool_test`](../tests/buffer_pool.c) | Pool bounds, overflow, allocation and reuse | 0.023 s |
| [`workload_telemetry_test`](../tests/workload_telemetry.c) | Service percentiles, recent samples and failed requests | 0.035 s |
| [`studio_test`](../host/memgov-studio/tests/studio_test.cpp) | Planning, controller failures, live control, recording and evidence replay (73 cases) | 10.200 s |

### Studio case timings

Each row below comes from a **separate invocation** using the case name as a filter. The names describe the behavior under test. Each invocation reported one pass and zero failures. Process startup and machine load affect short tests. Use the single-process time above for the full suite.

```powershell
.build\studio\studio_test.exe
.build\studio\studio_test.exe sdv_report_reproduces_the_archived_summary
```

| # | Case filter | Elapsed |
|---:|---|---:|
| 1 | `quiet_system_relaxes_tiers_to_their_maximum` | 22 ms |
| 2 | `growing_background_process_is_contained_to_keep_the_reserve` | 19 ms |
| 3 | `recurring_normal_peak_lowers_the_normal_tier_when_background_holds_a_lot` | 29 ms |
| 4 | `freezes_come_first_then_tightening_then_relaxing_then_removals` | 30 ms |
| 5 | `critical_demand_is_never_traded_away` | 16 ms |
| 6 | `guards_reject_protected_critical_out_of_bounds_rule_caps_and_repeats` | 24 ms |
| 7 | `a_cache_fill_is_not_a_trend_but_a_leak_is` | 27 ms |
| 8 | `a_process_held_at_its_cap_keeps_its_trend` | 17 ms |
| 9 | `plans_and_models_round_trip_through_json` | 14 ms |
| 10 | `observe_parses_memgov_samples` | 19 ms |
| 11 | `cap_below_current_never_fabricates_instant_reclaim` | 50 ms |
| 12 | `solver_failure_and_recovery_preserve_fallback_and_backoff` | 26 ms |
| 13 | `without_an_advisor_the_solver_is_the_top` | 18 ms |
| 14 | `deadline_turns_hangs_exceptions_and_errors_into_reasons` | 459 ms |
| 15 | `hung_planners_cannot_pile_up_threads` | 367 ms |
| 16 | `validation_refuses_what_planners_may_not_touch` | 21 ms |
| 17 | `hedge_shifts_weight_away_from_overshooting_linear_expert` | 19 ms |
| 18 | `system_drawdown_detects_unmodeled_shm_drain` | 61 ms |
| 19 | `profile_bank_records_oscillation_drops_and_peaks` | 119 ms |
| 20 | `sha256_evidence_digest_matches_known_vectors` | 33 ms |
| 21 | `quiet_system_changes_nothing_but_loosens_tiers` | 30 ms |
| 22 | `a_leak_gets_a_budget_and_the_reserve_holds` | 29 ms |
| 23 | `milp_is_never_worse_than_the_grid_it_starts_from` | 105 ms |
| 24 | `a_leak_held_at_its_budget_keeps_the_budget` | 85 ms |
| 25 | `never_caps_critical_or_rule_capped_processes` | 30 ms |
| 26 | `milp_objective_tracks_the_simulation` | 80 ms |
| 27 | `forty_processes_solve_within_the_time_limit_and_never_lose_to_the_warm_start` | 832 ms |
| 28 | `milp_never_loses_to_the_grid_on_the_preloaded_cases` | 2428 ms |
| 29 | `preloaded_cases_score_as_archived` | 2447 ms |
| 30 | `ssh_keeps_port_identity_and_pinned_host_file_as_arguments` | 17 ms |
| 31 | `tactical_advisor_commands_are_retired_before_any_connection` | 21 ms |
| 32 | `solver_rejects_stale_pid_identity_and_local_ownership` | 19 ms |
| 33 | `control_actions_require_same_origin` | 18 ms |
| 34 | `utc_stamp_matches_known_dates` | 26 ms |
| 35 | `records_stream_and_exact_csv` | 40 ms |
| 36 | `keeps_exact_lines_and_pages_by_index` | 20 ms |
| 37 | `nearest_rank_percentiles` | 19 ms |
| 38 | `dashboard_records_time_weighted_usage_and_declines_incomplete_windows` | 77 ms |
| 39 | `dashboard_test_controls_require_an_interactive_unrecorded_host` | 23 ms |
| 40 | `platform_comes_from_memgov_and_legacy_sessions_read_not_recorded` | 40 ms |
| 41 | `idle_buffer_returns_require_the_same_process_and_an_explicit_idle_target` | 32 ms |
| 42 | `reaction_latency_counts_only_kernel_triggers_and_cpu_adds_up_each_lifetime` | 30 ms |
| 43 | `forecast_error_compares_the_prediction_with_the_window_that_followed` | 40 ms |
| 44 | `incomplete_or_contradictory_counters_cannot_be_scored` | 17 ms |
| 45 | `recorded_cockpit_and_controller_restart_match_the_workload` | 136 ms |
| 46 | `services_and_the_reclaim_ledger_are_read_and_checked` | 32 ms |
| 47 | `private_ratio_needs_equal_work_and_independent_pid_samples_inside_each_hold` | 20 ms |
| 48 | `adaptive_arm_reports_its_limit_and_rejects_impossible_buffers` | 18 ms |
| 49 | `embedded_battery_parses_and_every_scenario_is_complete` | 30 ms |
| 50 | `city_driving_releases_reverse_buffers_and_reroutes_during_the_call_in_both_legs` | 20 ms |
| 51 | `drive_pressure_demos_keep_the_same_apps_open_for_both_legs` | 21 ms |
| 52 | `bus_drive_is_opt_in_and_stages_the_same_workloads_for_both_modes` | 21 ms |
| 53 | `long_cockpit_is_opt_in_and_has_bounded_whole_cycles` | 23 ms |
| 54 | `ram_scaling_keeps_the_reference_vm_unchanged_and_scales_marked_sizes` | 20 ms |
| 55 | `lookup_and_evaluate_follow_dotted_paths` | 18 ms |
| 56 | `workload_commands_detach_and_substitute_seconds` | 20 ms |
| 57 | `a_green_counter_requires_the_right_mode_workload_and_duration` | 18 ms |
| 58 | `long_cockpit_rejects_missing_service_events_and_failed_services` | 22 ms |
| 59 | `rejudges_every_archived_scenario_from_raw_evidence` | 378 ms |
| 60 | `runs_every_mode_once_per_round_and_balances_start_position` | 21 ms |
| 61 | `rejects_unresolved_workload_variables_before_starting_battery` | 18 ms |
| 62 | `pairs_within_scenario_and_round_even_after_failed_expectations` | 21 ms |
| 63 | `lower_is_better_metrics_give_a_reduction_factor_and_a_criterion` | 17 ms |
| 64 | `lowest_proven_capacity_and_saving_with_errors_kept_apart` | 41 ms |
| 65 | `sdv_report_reproduces_the_archived_summary` | 169 ms |
| 66 | `evidence_arithmetic_matches_python` | 19 ms |
| 67 | `verify_evidence_replays_an_archived_campaign` | 922 ms |
| 68 | `host_api_requires_its_bearer_token` | 88 ms |
| 69 | `host_api_without_a_token_keeps_the_origin_check_and_has_no_ui` | 31 ms |
| 70 | `host_listens_on_loopback_or_requires_a_token` | 14 ms |
| 71 | `local_transport_runs_commands_here_without_ssh` | 25 ms |
| 72 | `studio_relays_api_calls_to_the_host_with_the_token` | 22 ms |
| 73 | `studio_reports_an_unreachable_host_and_rejects_unsafe_options` | 2072 ms |

## QNX target

The December 15 run on the AMD laptop started from the current tree: it rebuilt every test program, copied them to the target and ran all suites with exit code 0. The log has no per-suite timestamps.

| Suite | Passed | Scope |
|---|---:|---|
| [Integration](../tests/memgov_integration_test.c) | 83/83 | Kernel limits, recovery, leases, admission, reclaim, privileges, ruleset replacement and platform probes |
| [Standalone](../tests/memgov_run_test.c) | 126/126 | Startup, managed workloads, supervisor recovery, solver and provider modes, shutdown and cleanup |
| [Advisor](../tests/memgov_advisor_test.c) | 74/74 | Provider contract plus QNX worker timeouts, cancellation and mocked API exchanges |
| [Session](../tests/memgov_session_test.c) | 472/472 | C recording, replay, reports, and the HTTP server that shares the Studio screen from the target |

Use a dedicated test target with SSH access and stop any existing MANGO runtime first. The script deploys test programs and exercises process failures. Omit `-NoBuild` to rebuild. The earlier [Arm64 run](sessions/qemu-aarch64/) used the 48-check integration suite. Keep some free space on the target's `/persist` partition: a full disk makes the copy step fail.

```powershell
scripts\test-memgov.ps1 -HostAddress <target> -NoBuild
```

<details>
<summary>The 283 named checks of the first three suites in execution order, transcribed from the target log (the session suite prints one total)</summary>

**engine unit tests on the target**

1. policy engine tests pass on QNX

**start**

2. /dev/MANGO is registered
3. status is valid JSON with exact totals
4. cat /dev/MANGO shows a status table
5. qnxuser cannot run root-only mangoctl from root home (expected: permission denied)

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

15. MANGO keeps sampling without any host connected

**stop restores limits**

16. MANGO exits cleanly and restores limits
17. /dev/MANGO is gone
18. released leaker can allocate again

**control lease (fallback when the host controller stops)**

19. lease is granted and the controller can change a tier
20. expired lease: MANGO puts the tier back and counts a fallback
21. released lease: MANGO removes the remote cap at once

**crash recovery (MANGO killed with limits in force)**

22. MANGO keeps a journal with the limits in force
23. a SIGKILLed MANGO leaves the state file behind
24. the next MANGO clears the stale limits before it starts

**mango-guard (MANGO hangs or dies)**

25. guard detects a hung MANGO (SIGSTOP) and restarts it
26. guard restarts a killed MANGO (SIGKILL)
27. stopping the guard stops MANGO cleanly

**budgets and DCMD_MEMGOV_POLICY**

28. a budget-aware process learns its 2 MiB budget from MANGO
29. it sizes its buffer to fit and still verifies the whole image
30. without MANGO the same program buffers the whole image (no budget, same CRC)

**limit ownership: original limits, process identity, torn journal**

31. test processes start with their own soft data limits (400 MiB, 32 MiB) and a readable start time
32. cannot start enforcement with an unwritable configured journal
33. failed journal leaves original data and freemem limits in force
34. loss of a live journal rejects the in-flight cap and restores prior limits
35. the 64 MiB budget caps the process that had 400 MiB (minus the .bss/stack gap)
36. a competing guard cannot recover a live owner's journal or remove its limits
37. a stricter limit the process already had (32 MiB) is kept, not loosened to the budget
38. a clean stop puts back the original 400 MiB (not unlimited) and the original tier
39. and leaves the stricter 32 MiB limit as it was
40. a killed MANGO leaves its 64 MiB cap behind
41. the next MANGO restores the original 400 MiB from the journal
42. mango-guard restores the journaled originals of a killed MANGO
43. stopping the guard leaves the original 400 MiB
44. a journal entry with another start time is not touched (PID reuse)
45. the same entry with the right start time is restored (to the journaled 100 MiB original)
46. a torn journal is reported unreadable and nothing is touched
47. unreadable journal survives shutdown for inspection

**admission and verified reclaim (DCMD_MEMGOV_REQUEST, MEMGOV_EVENT_RECLAIM)**

48. a request beyond the headroom makes MANGO ask the idle service for memory
49. the release is verified: credited = min(acknowledged, private-memory drop) > 0
50. the request is granted after the verified release, above the reserve
51. the grant raises the 16 MiB budget for the busy phase
52. the service gives the grant back after its busy phase and is back under its budget
53. the requester did all its work with the full working set

**target unit tests, platform, hardening and shm orphan detection**

54. learned-rule engine tests pass on QNX
55. agent investigator & KB tests pass on QNX
56. mango-identify classifies the live QNX target platform

**authenticated ruleset replacement on the live resource manager**

57. fenced controller receives a complete token
58. local deployment blocked by a live controller
59. holder can install a shadow rule
60. same live ruleset is idempotent
61. same version cannot change content
62. empty ruleset retains its version against rollback
63. released token cannot retry or deploy as a local administrator
64. partial token cannot become a local deployment
65. truncated rulesets rejected
66. failed updates leave live state intact and local administration available
67. live plan rejects a replay against changed tiers
68. a two-tier batch consumes one decision and the third batch is rate limited
69. live-plan release restores both configured tiers
70. io_unblock replies EINTR immediately when a blocked stream reader is signaled
71. mangoctl fault resume-MANGO unfreezes a SIGSTOPd MANGO without opening /dev/MANGO
72. expired-lease takeover reverts old remote tier before granting the new lease
73. mango-agent detects an unmapped /dev/shmem orphan via DCMD_PROC_MAPINFO
74. MANGO reports a fixed-priority dispatch channel
75. MANGO locks unused root abilities via QNX procmgr_ability()

**least privilege: MANGO as qnxuser governs a root process (procmgr_ability allowlist)**

76. MANGO -u runs as uid 1000 with the locked non-root ability allowlist
77. as uid 1000 it still freezes a leaking root process (RLIMIT_PEER) and journals it
78. the leak freeze also caps RLIMIT_AS (thread stacks, shared memory) and journals it
79. the RLIMIT_DATA value leaves out what PRIVATE_MEM counts but RLIMIT_DATA does not (data_gap)
80. the frozen root leaker stops growing
81. a clean stop as uid 1000 restores DATA, FREEMEM and AS on the root process

**mango-guard gives up: the static RLIMIT_FREEMEM tiers stay (layer 1 keeps protecting)**

82. after giving up the guard keeps the tiers and lifts only the per-process caps
83. a MANGO started later still restores the kept tiers from the journal

**launcher and standalone runtime (`memgov-run-test`)**

84. help without starting services
85. invalid CLI rejected
86. missing configuration leaves no controller
87. offline local startup, including quoted data path
88. MANGO is responding
89. launcher registration is visible while running
90. duplicate launcher rejected across data directories
91. duplicate start leaves running controller intact
92. real managed workload completes
93. workload follows MANGO and preserves results
94. local policy reduces the requested cache capacity
95. guard restarts killed MANGO and local supervisor reconnects
96. launcher exits with expected status
97. MANGO resource removed after stop
98. no owned services left running
99. owned agent socket removed
100. knowledge survives shutdown
101. capture original data limit
102. restart with existing knowledge directory
103. local policy enforces a real process memory limit
104. local supervisor uses a direct socket and holds the lease
105. suspend agent with the connection open
106. resume the same agent
107. governor keeps sampling and expires the lease during agent silence
108. the local process limit survives lease expiry
109. supervisor detects silence, reconnects and reacquires control without a governor restart
110. inject supervisor crash
111. supervisor failure keeps MANGO's basic policy running
112. launcher exits with expected status
113. MANGO resource removed after stop
114. no owned services left running
115. owned agent socket removed
116. shutdown restores the exact original memory limit
117. partial startup failure cleans up MANGO
118. partial startup failure cleans up agent socket
119. start after failed startup
120. inject guard crash
121. dead guard does not leave an orphan MANGO
122. guard crash cleanup restores process limits
123. start after guard crash
124. inject agent crash
125. agent failure keeps MANGO's basic policy running
126. launcher exits with expected status
127. MANGO resource removed after stop
128. no owned services left running
129. owned agent socket removed
130. start a separately owned MANGO
131. launcher refuses to take over a separately owned MANGO
132. separate owner can still stop its MANGO
133. existing socket path is preserved
134. standalone starts with the configured advisor provider
135. real grant denial triggers advisor incident analysis
136. configured advisor produces the expected result or fallback
137. local control and lease renewal continue while the advisor waits
138. validated AI proposal reaches QNX in shadow mode
139. launcher exits with expected status
140. MANGO resource removed after stop
141. no owned services left running
142. owned agent socket removed
143. standalone starts with the configured advisor provider
144. real grant denial triggers advisor incident analysis
145. configured advisor produces the expected result or fallback
146. local control and lease renewal continue while the advisor waits
147. launcher exits with expected status
148. MANGO resource removed after stop
149. no owned services left running
150. owned agent socket removed
151. standalone starts with the configured advisor provider
152. real grant denial triggers advisor incident analysis
153. configured advisor produces the expected result or fallback
154. local control and lease renewal continue while the advisor waits
155. launcher exits with expected status
156. MANGO resource removed after stop
157. no owned services left running
158. owned agent socket removed
159. standalone starts with the configured advisor provider
160. real grant denial triggers advisor incident analysis
161. configured advisor produces the expected result or fallback
162. local control and lease renewal continue while the advisor waits
163. launcher exits with expected status
164. MANGO resource removed after stop
165. no owned services left running
166. owned agent socket removed
167. advisor runs restore the original process memory limit
168. status reports a stopped launcher
169. stop is idempotent and restart requires a running launcher
170. capture limit before detached startup
171. default startup returns only after the detached services are ready
172. status finds the daemon without its config paths
173. daemon has its own session and process group after the caller exits
174. deliver terminal hangup to detached launcher
175. terminal hangup leaves detached control running
176. detached runtime enforces its chosen policy
177. read controller before command restart
178. restart acknowledges a fresh controller with an active local lease
179. restart retains config paths and persistent knowledge
180. inject detached agent failure
181. status exposes degraded service health
182. restart restores a degraded stack
183. stop works even if the startup config was removed
184. stop acknowledges after services and registration are removed
185. command stop restores the exact original process limit
186. detached startup failure is returned to its caller after cleanup
187. start detached stack after startup failure
188. failed restart reports failure and leaves no partial controller
189. capture limit before C solver test
190. standalone C solver starts without the studio or an advisor
191. C solver contains real growth through the agent and QNX RLIMIT_DATA
192. solver computation keeps lease renewal running
193. fenced test controller preempts the solver
194. preemption removes solver caps
195. read fresh command timestamp
196. cap command rejects an old fencing token
197. cap command rejects stale telemetry
198. cap command rejects reused process identity
199. cap command rejects a changed executable
200. cap command rejects a changed policy
201. cap command rejects a limit below current usage
202. cap command leaves protected or unmanaged services alone
203. fresh fenced command enforces the requested cap
204. test controller releases its lease
205. lease release restores the exact original limit
206. launcher exits with expected status
207. MANGO resource removed after stop
208. no owned services left running
209. owned agent socket removed

**advisor (`memgov-advisor-test`)**

210. advisor accepts the bounded response contract
211. invalid advisor document rejected before actions
212. invalid advisor document rejected before actions
213. invalid advisor document rejected before actions
214. invalid advisor document rejected before actions
215. invalid advisor document rejected before actions
216. invalid advisor document rejected before actions
217. invalid advisor document rejected before actions
218. invalid advisor document rejected before actions
219. invalid advisor document rejected before actions
220. invalid advisor document rejected before actions
221. invalid advisor document rejected before actions
222. invalid advisor document rejected before actions
223. invalid advisor document rejected before actions
224. invalid advisor document rejected before actions
225. invalid advisor document rejected before actions
226. invalid advisor document rejected before actions
227. invalid advisor document rejected before actions
228. invalid advisor document rejected before actions
229. incomplete Responses reply rejected
230. Responses refusal rejected
231. Chat Completions answer extracted
232. truncated Chat Completions answer rejected
233. Chat Completions refusal rejected
234. two Chat Completions answers rejected
235. non-text Chat Completions content rejected
236. AI cannot bypass rule grammar or protected targets
237. AI cannot bypass rule grammar or protected targets
238. AI cannot bypass rule grammar or protected targets
239. AI cannot bypass rule grammar or protected targets
240. valid AI rule starts in shadow mode
241. AI rule cannot activate without measured shadow evidence
242. one measured hit is insufficient for an AI rule
243. false alarm blocks AI rule promotion
244. AI rule promotes only after its stricter evidence floor
245. mined rule begins in shadow
246. deterministic mining retains configured promotion threshold
247. strategic improvements are accepted as bounded advice
248. invalid strategic improvement is rejected
249. strategic improvements cannot exceed the bounded count
250. strategic diagnosis persists and reloads after restart
251. open scratch memory file for corruption test
252. corrupt strategic memory is ignored
253. same AI rule reuses its persistent candidate identity
254. rule measurements survive reload of the checked candidate knowledge file
255. parse historical diagnosis
256. historical diagnosis retrieves measured rule outcomes
257. changed version cannot inherit old outcome attribution
258. changed body cannot inherit old outcome attribution
259. parse legacy diagnosis without rule version
260. legacy diagnosis cannot claim measured outcomes without version evidence
261. confirmed solver change preserves holdoff
262. uncertain delivery preserves solver holdoff
263. reclaim refusal cannot cancel solver holdoff
264. explicit solver refusal permits fresh recomputation
265. https endpoints of any provider accepted
266. plain http accepted only to this machine (local model servers)
267. remote http, user info, quotes, newlines and other schemes refused
268. OpenAI's endpoint defaults to the archived campaigns' model
269. another endpoint needs an explicit model
270. missing key named by ai.key_env produces a bounded error
271. API header injection rejected
272. test runs from its directory with a stand-in curl
273. local provider completes a native C exchange
274. unread stdin cannot hang the QNX advisor worker
275. timed-out provider is reaped
276. oversized output rejected
277. provider can recover after timeout
278. asynchronous provider starts independently
279. shutdown cancels and reaps a running provider
280. Responses API exchange with OpenAI's defaults (mocked curl, no network)
281. temporary API request removed
282. Chat Completions exchange with a keyless local server (mocked curl, no network)
283. temporary API request removed after the chat exchange

</details>

## Latency A/B

[`scripts\test-latency.ps1`](../scripts/test-latency.ps1) builds the programs, copies them to the target, runs [`latency-ab.sh`](../scripts/target/latency-ab.sh) there and judges the result. It runs one 60 fps renderer and three cache services, once with MANGO OFF and once ON, and fails when a service does not complete, when MANGO ON misses more renderer frames than OFF, or when the mean request p99 rises by more than 25 %. The method, options and the way a test reaches QNX are in [latency-benchmark.md](latency-benchmark.md).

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

The p99 ranges overlap (OFF 540-637 us, ON 497-568 us), so the differences are noise. A second run the same day, after the rename and the Host/Studio split, gave 565.4 us OFF and 555.0 us ON (-1.9 %), again with overlapping ranges; see [the latency benchmark](latency-benchmark.md#recorded-results). Neither condition missed a renderer frame. MANGO ON trimmed the caches to 9.8-13.5 MiB, which cost 0.1-4.5 % of the hits and 5.2 MiB less free RAM consumed.

## Reactive uploads

[`scripts\test-reactive.ps1`](../scripts/test-reactive.ps1) runs the [delivery-van drive](sdv-experiment.md) with reactive MANGO (no learned rules, no planner, a 15% map-cache reserve) once per seed and repeat, reads each run with `mango-host sdv-report` and fails if any run completes fewer uploads than it has legs. The uploader's refused allocations are printed for each run and judge the result only with `-MaxRefused`. The default is seeds 7 and 99, two repeats each, about 40 minutes.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\test-reactive.ps1 -HostAddress <target>
```

Recorded December 15 on the AMD laptop. Every run that finished completed 6/6 uploads:

| Seed | Run | Uploads | Refused allocations |
|---:|---|---:|---:|
| 7 | [`131118`](sessions/sdv/sdv-20261215-131118-memgov-reactive-test-s7-r1/summary.json) | 6/6 | 0 |
| 7 | [`134602`](sessions/sdv/sdv-20261215-134602-memgov-reactive-test-s7-r1/summary.json) | 6/6 | 0 |
| 99 | [`130041`](sessions/sdv/sdv-20261215-130041-memgov-reactive-test-s99-r1/summary.json) | 6/6 | 3 |
| 99 | [`135602`](sessions/sdv/sdv-20261215-135602-memgov-reactive-test-s99-r1/summary.json) | 6/6 | 2 |

A fifth drive (seed 7) stalled on the target and is not counted. [Why a 15% reserve, what it costs and the discarded run](sdv-experiment.md#7-reactive-mango-with-a-larger-reserve-completes-every-upload).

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

The runner writes the comparison under `sessions\<stamp>-battery\`. The December 15 run on the AMD laptop took 1,133 s from start to finish, exited with code 0, and all 11 judged runs passed their expectations (the 4 baseline runs are recorded, not judged). Read the [test audit](test-audit.md) for measurement caveats and the [delivery-van archive](sessions/sdv/) for the separate eight-minute experiment. The four live-cockpit scenarios added afterwards (`city-driving`, `bus-drive`, `drive-update`, `drive-leak`) were not part of that run and have not been re-run since the rename.
