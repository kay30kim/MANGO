# MANGO controller protocol (mgp/1)

This is the contract between a target and its supervisory controllers. Every target runs MANGO (the
resource manager that enforces memory policy) and mango-agent, the gateway that implements this
protocol. A supervisory controller is mango-supervisor or any other program that speaks mgp/1.

The design rules come first, because the rest follows from them:

1. **The target keeps final authority.** Controllers propose; MANGO decides. Every command and
   every ruleset is re-checked by MANGO itself (token, age, bounds, grammar, activation guard),
   whatever the controller already checked.
2. **No network dependency in enforcement.** MANGO formats NDJSON into a bounded in-memory
   ring and accepts binary devctl requests. The agent and supervisor handle sockets and protocol
   parsing. A remote controller can run the SSH bridge separately.
3. **Losing every controller is a normal state.** When the lease is not renewed, MANGO falls back to
   its own policy and to the validated rules stored on the target.

## Transport, identity, authentication

| Layer | Local controller | Remote controller |
|---|---|---|
| byte stream | Unix socket `/data/home/root/memgov/agent.sock` (umask 077, root-owned directory) | `ssh root@target /data/home/root/memgov/mango-agent --link` bridges stdin/stdout to that socket |
| authentication | the socket's file permissions (root) | OpenSSH public key (root's `authorized_keys`) |
| encryption | not needed (same host) | OpenSSH |
| liveness | agent heartbeat every 1 s | the same, plus `ServerAliveInterval=1 ServerAliveCountMax=3` on ssh |

The local supervisor opens `link=unix:/absolute/socket/path` directly on QNX. The foreground
launcher selects its private data directory's `agent.sock`. Command links still run a configured
executable through a shell, so protect the configuration like a script. The agent has no TCP listener.
The SSH server's own authentication settings apply. Roles are self-declared by trusted clients.

* **Role.** In `hello` the controller declares `observer`, `standby` or `primary`. An observer cannot
  hold the lease, send commands or deploy rules.
* **Lease.** Commands and deployments need the fenced lease (below).
* **MANGO's own checks.** Fenced cap commands exclude critical, protected and unmanaged processes.
  Tier and cap changes share a rate limit. Rule size, grammar and activation are checked separately.
  A CRC detects accidental corruption. The boot rules file is trusted and needs filesystem protection.

Identity: the target reports its host name and a per-connection session id in the `hello` ack. A
controller names itself (`controller`). Telemetry identifies lease holders. The recovery journal
records process identities and limits.

## Framing and versioning

* One JSON object per line (NDJSON), UTF-8/ASCII, `\n` terminated.
* Every message carries `"v": 1`. A message with another version is answered with
  `error/version` and ignored. A new major version gets a new number. Fields may be added within a
  version; receivers ignore unknown fields.
* Line limits: 64 KiB from a controller and 128 KiB from the agent. A longer line is dropped whole
  and never split into fragments that could parse as something else. The parser (`mg_json.h`) is
  bounded in tokens and depth and structurally strict.

## Sequence numbers, duplicates, idempotency

* Every request carries `seq`, strictly increasing within a session (one connection).
* The agent answers every request with exactly one `ack` (or `error`) whose `re` is the request's
  `seq`.
* A request whose `seq` is not above the last one is a duplicate. If its ack is still in the 16-entry
  ack cache, the same ack is sent again and the request is **not executed again**. Otherwise the
  answer is `error/stale_seq`.
* Idempotent by content:
  * deploying the ruleset that is already installed answers `already installed (idempotent)`;
  * renewing a lease with the current token only extends it;
  * a command carries its target-clock basis and TTL, so a late replay is refused as stale.
* Agent-to-controller messages carry their own `seq` (per agent), so a controller can detect gaps
  in telemetry.

## Timeouts, backpressure, bounded queues

| Item | Bound |
|---|---|
| controller request without an answer | the controller gives up after 5 s (mango-supervisor logs a timeout) |
| link silence | 5 s without any message (heartbeats are every 1 s): the controller drops and reconnects the link with backoff 1, 2, 4 ... 30 s |
| agent output queue per controller | 1 MiB. Above 75 % full, telemetry is dropped first (counted in `tel_dropped` and reported in every heartbeat). If even an essential message (ack, incident, rule outcome) does not fit, the controller is not reading and is disconnected. |
| controllers per agent | 4. A fifth connection is refused with `error/busy`. |
| probes | 4 per second per controller; each result at most 24 KiB |
| MANGO's telemetry ring | 256 records. A slow reader loses the oldest ones and gets an `overflow` record; MANGO never blocks on a reader. |
| supervisor send queue | 256 messages, written by its own thread, so a stalled network never blocks the control loop |

## Arbitration: the fenced lease

**MANGO owns the lease.** A live fenced lease excludes other writers. The older Studio
and administrative paths remain available without a fenced holder and rely on trusted writers.
Use one legacy writer at a time. For a standalone target use Studio with `--no-optimizer`.

* `DCMD_MEMGOV_LEASE2`: the request carries holder, mode, priority (1–9), duration and token. The
  token is (epoch, nonce): the epoch increases on every grant; the nonce is random per grant.
* Outcomes:
  * `granted`: the lease was free;
  * `renewed`: the right token;
  * `released`: the right token with ms = 0;
  * `preempted`: a strictly higher priority took it from a live holder; MANGO first falls back,
    then grants;
  * `busy`: a live holder with equal or higher priority;
  * `stale`: a wrong or expired token.
* **Fencing.** Every command (`DCMD_MEMGOV_COMMAND`) and every deployment while a fenced lease is live
  must present the current token. A controller that lost the lease, through expiry, preemption or a
  partition, gets `stale` and changes nothing, even if its messages arrive late. While a fenced lease
  is live, the older token-less requests (`SET_PROC`, `SET_TIER`, `LEASE`, `LIVE_PLAN`) are refused
  (`EBUSY` or `EPERM`). A supplied rules token always requires a matching live lease, even
  on a retry. Only a permitted local devctl caller may use a zero token with no active controller.
* **Split brain.** Two controllers can both believe they are primary, for example on both sides of a
  partition. Only the one whose token MANGO accepts can act. The other sees `stale`, `busy` or
  `fenced` and steps down.
* **Expiry and fallback.** If the holder does not renew within `ms`, MANGO falls back on its own
  tick. It restores configured classes and tiers, drops remote caps and runs its rules. If the
  controller's link closes, the agent releases the lease at once instead of waiting.
* **Hysteresis.** mango-supervisor, as standby, takes a free lease only after it has stayed free for
  `standby.takeover_ms` (2 s). As primary, it preempts a lower-priority holder only after its own link
  has been up for `primary.preempt_after_ms` (5 s). A flapping primary therefore does not keep
  preempting the standby.

## Messages

Controller to agent (requests):

| type | fields | effect |
|---|---|---|
| `hello` | `controller`, `role` (primary/standby/observer), `priority`, `telemetry` (all/events/none) | capability negotiation; must come first |
| `lease` | `op` (acquire/renew/release), `ms`, `mode` | relayed to `DCMD_MEMGOV_LEASE2` with the session's token (the token stays on the target) |
| `command` | `epoch`, `op` (ping/set_tier/set_cap/reclaim), `cls`, `tier`, `glob`, `mib`, `basis_t_ns`, `ttl_ms`, `reason` | relayed to `DCMD_MEMGOV_COMMAND`. The agent refuses an epoch that is not the session's own (fencing at the agent too). MANGO refuses stale or out-of-bounds commands. |
| `rules` | `epoch`, `text` (a whole ruleset, at most 10 KiB including its canonical storage form) | Requires this session's current epoch. The agent forwards its token to `DCMD_MEMGOV_RULES`. Check both `installed` and `persisted` in the reply. |
| `probe` | `probe` (accounting/shm/vmstat/history/incidents/profiles/rules/ruleset/heap), `glob`, `seconds`, `n` | typed, bounded diagnostics; rate-limited |
| `ping` | | `pong` |
| `bye` | | releases the lease if held, then closes |

`set_cap` additionally requires `pid`, `start_ns`, `name_crc` (CRC-32 of the
telemetry process name), `expected_cap`, `cls` (expected class) and `cap` in bytes.
The governor rechecks identity, current usage and policy; critical/protected/unmanaged
processes and configured/leak/pressure budgets cannot be changed. A positive cap
must be at least current usage and `cap.min`; zero removes a remote cap. The native
command keeps its original size by sharing the reclaim-pattern storage with cap
identity fields. Deploy matching governor/agent/supervisor binaries for this new op.

Agent to controller:

| type | content |
|---|---|
| `ack` | `re`, `ok`, `code` (errno), `message`, plus request-specific fields: `outcome`, `epoch`, `holds` for leases, `applied` for commands, `installed`, `set_version`, `persisted` for rules, `probe` and `data` for probes |
| `tel` | `rec`: one MANGO record (sample, decision, event, lease event) as MANGO published it |
| `hb` | every 1 s: MANGO up, level, free, total, lease holder and time left, `you_hold`, `epoch`, `queue`, `tel_dropped`, `incident_open` |
| `incident` | `phase: open` (trigger, bounded evidence at the trigger) and `phase: close` (the full record with investigator finding, recurrence, novelty, recovered status, contiguous failures and up to eight typed failure-log events) |
| `rule_outcome` | a learned rule's firing judged 30 s later: `incident_followed` (with lead time), `no_incident`, `during_incident` |
| `agent` | `memgov_up` / `memgov_down` |
| `error` | `re`, `code` (bad_json, version, no_seq, stale_seq, no_hello, unknown_type, busy), `message` |

## Telemetry, snapshots, reconciliation

* Telemetry is MANGO's own record stream, wrapped in `tel` and forwarded without being reinterpreted.
  `telemetry: events` sends only decisions and events, for low-bandwidth links.
  Samples include configured tier bounds, critical exit percentage and minimum cap,
  so a planner connecting after startup can use the actual target configuration.
  A sample record holds 8 KiB, so on a busy target its process list can be cut short. The governor
  lists managed processes first and reports `procs_total` (every process), `procs_listed` and
  `managed_total` (managed processes). A planner treats the list as complete when it holds every
  managed process; a cut that loses only unmanaged processes is harmless, and a missing managed
  process makes the sample unusable.
* A snapshot of the target's state is available at any time:
  * `hello` ack: MANGO status, lease, ruleset version, knowledge-base counts;
  * the `rules` and `ruleset` probes: what MANGO runs and what is persisted;
  * the `incidents` and `profiles` probes: recent incidents and workload knowledge.
* **Reconciliation.** On connection, governor restart and takeover the supervisor refreshes the
  agent's persisted snapshot. Deployment waits for a matching probe sequence and a CRC-checked
  version at least as new as the latest known one. Missing or stale snapshots are retried after
  five seconds. Persistence and installation can diverge. Use the live `rules` probe to diagnose it.
* **Upgrade controllers together.** Older mgp/1 writers omitting `epoch` on `rules` get `ESTALE`.
  Start the text with one `set N` header. Only a canonically identical live set may reuse its version.
  A higher version is required even after clearing the set. Version history across restarts depends
  on the boot file. The supervisor's candidates, training evidence and AI logs remain separate.

## Resource limits on the target

| Component | Bound |
|---|---|
| mango-agent | static buffers; 4 controllers × (1 MiB output + 64 KiB input); 80 samples × 96 processes of history; 32 incidents, 64 fingerprints, 64 profiles, 32 rule statistics |
| a `/dev/shmem` mapping scan | at most 512 processes × 1024 mappings |
| MANGO's learned rules | at most 32 rules × 4 conditions, 64 distinct globs, 10 KiB of text. Evaluation costs O(rules × conditions × processes) bit tests per tick. |

## Failure behaviour (measured: docs/experiments.md)

| Failure | What happens |
|---|---|
| controller process dies or the PC disappears (TCP closes) | the link process sees end of input; the agent closes the session and releases the lease at once; MANGO falls back |
| network stalls (no FIN, no RST) | the lease is no longer renewed; MANGO's lease expires after `ms` and MANGO falls back on its own tick; the stalled controller's late messages are refused by fencing |
| mango-agent dies | the lease is not renewed and MANGO falls back on expiry; telemetry for controllers stops; MANGO is unaffected |
| MANGO restarts | it reloads the validated ruleset from the knowledge base (CRC-checked); the agent reconnects its stream (`memgov_down`/`memgov_up`) |
| a knowledge file is damaged | its CRC fails, it is ignored and reported, and the defaults apply |
