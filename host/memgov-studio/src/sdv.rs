//! `memgov-studio sdv-report <run>... [--json]`: the delivery-van cockpit experiment
//! (docs/sdv-experiment.md, scripts\run-sdv.ps1). One column per run: physical memory from memgov's
//! samples (free RAM is pages_free; per-process private memory is wired on QNX, so it is physical),
//! the service each workload delivered (from its own log), and what memgov did (its events).
//! Every run also gets `timeline.csv` (exact bytes and nanoseconds, one row per memgov sample) and
//! `summary.json` in its directory.

use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::fs;
use std::path::Path;

const SERVICES: [&str; 6] = ["cluster", "surround-view", "nav-maps", "assistant", "ota-agent", "fleet-sync"];
const MIB: f64 = 1048576.0;
// The drive (scripts/target/sdv-drive.sh) and the pressure levels (config/memgov-sdv.conf).
const CYCLE_S: f64 = 80.0;
const REVERSE_S: f64 = 43.0;
const PARK_S: f64 = 15.0;
const LOW_PCT: f64 = 6.0;
const CRIT_PCT: f64 = 3.0;

fn last_json(text: &str) -> Value {
    text.lines().rev().find(|l| l.starts_with('{')).and_then(|l| serde_json::from_str(l).ok()).unwrap_or(Value::Null)
}

fn kv(line: &str, key: &str) -> Option<f64> {
    line.split_whitespace().find_map(|w| w.strip_prefix(key).and_then(|v| v.strip_prefix('=')).and_then(|v| v.parse().ok()))
}

/// nav-maps prints its drive's t0 in its first line: "... t0_ns <ns>, ...".
fn drive_t0(nav_log: &str) -> Option<f64> {
    let first = nav_log.lines().next()?.replace(',', " ");
    let mut w = first.split_whitespace();
    while let Some(x) = w.next() {
        if x == "t0_ns" { return w.next()?.parse().ok(); }
    }
    None
}

struct Sample {
    t: f64,             // s since the drive's t0
    free: u64,
    carve: u64,         // soc-carveout's private memory (the lab instrument)
    private: [u64; 6],  // per service (fleet-sync: every instance)
    memgov_cpu_ns: u64,
    memgov_private: u64,
}

/// Time-weighted integral of f over the samples inside [0, end): each sample holds until the next
/// (at most 2 s, so a gap in the stream is not filled in).
fn integrate(s: &[Sample], end: f64, f: impl Fn(&Sample) -> f64) -> f64 {
    let mut acc = 0.0;
    for (i, x) in s.iter().enumerate() {
        let next = s.get(i + 1).map(|y| y.t).unwrap_or(end).min(end);
        let dt = (next - x.t).clamp(0.0, 2.0);
        acc += f(x) * dt;
    }
    acc
}

pub fn analyse(dir: &Path) -> Result<Value, String> {
    let read = |p: &str| fs::read_to_string(dir.join(p)).map_err(|e| format!("{}: {}", dir.join(p).display(), e));
    let meta: Value = serde_json::from_str(&read("meta.json")?).map_err(|e| e.to_string())?;
    let cycles = meta["cycles"].as_f64().unwrap_or(6.0);
    let end = cycles * CYCLE_S;
    let nav_log = read("workloads/nav-maps.log")?;
    let t0 = drive_t0(&nav_log).ok_or("nav-maps.log: no t0_ns")?;

    // ---- memgov's samples and events
    let stream = read("stream.ndjson")?;
    let mut samples: Vec<Sample> = vec![];
    let mut total = meta["total_bytes"].as_u64().unwrap_or(0);
    let mut kinds: BTreeMap<String, u64> = BTreeMap::new();
    let mut grants: Vec<Value> = vec![];
    let mut asked: BTreeMap<String, u64> = BTreeMap::new();
    let mut denied = 0u64;
    let mut rule_events: Vec<Value> = vec![];
    let mut proactive: Vec<Value> = vec![];
    // memgov's level decisions (exact: decided on the free-memory trigger, not on the 2 Hz samples)
    let mut levels: Vec<(f64, String, u64)> = vec![];     // (t, new level, free bytes in the reason)
    let mut freezes = 0u64;
    let mut freeze_targets: BTreeMap<String, u64> = BTreeMap::new();
    let mut freeze_detail: Vec<Value> = vec![];
    for line in stream.lines() {
        let v: Value = match serde_json::from_str(line) { Ok(v) => v, Err(_) => continue };
        let t = (v["t_ns"].as_f64().unwrap_or(0.0) - t0) / 1e9;
        match v["type"].as_str() {
            Some("sample") => {
                if t < 0.0 || t >= end { continue; }
                total = v["total"].as_u64().unwrap_or(total);
                let mut p = [0u64; 6];
                let mut carve = 0u64;
                for pr in v["procs"].as_array().into_iter().flatten() {
                    if let Some(k) = SERVICES.iter().position(|s| Some(*s) == pr["name"].as_str()) { p[k] += pr["private"].as_u64().unwrap_or(0); }
                    if pr["name"] == "soc-carveout" { carve += pr["private"].as_u64().unwrap_or(0); }
                }
                samples.push(Sample { t, free: v["free"].as_u64().unwrap_or(0), carve, private: p,
                    memgov_cpu_ns: v["memgov"]["cpu_ns"].as_u64().unwrap_or(0), memgov_private: v["memgov"]["private"].as_u64().unwrap_or(0) });
            }
            Some("decision") => {
                if t < 0.0 || t >= end { continue; }
                let action = v["action"].as_str().unwrap_or("");
                if action == "level" {
                    let reason = v["reason"].as_str().unwrap_or("");
                    let free = reason.strip_prefix("free ").and_then(|r| r.split_whitespace().next()).and_then(|x| x.parse().ok()).unwrap_or(0);
                    levels.push((t, v["new"].as_str().unwrap_or("").to_string(), free));
                } else if action == "cap" && v["reason"].as_str().unwrap_or("").contains("frozen at current usage") {
                    freezes += 1;
                    *freeze_targets.entry(v["name"].as_str().unwrap_or("").to_string()).or_default() += 1;
                    freeze_detail.push(json!({"t_s": t, "name": v["name"], "event": "frozen", "cap_bytes": v["new"]}));
                } else if (action == "cap" || action == "uncap") && v["reason"].as_str().unwrap_or("").contains("released after") {
                    let ms = v["reason"].as_str().unwrap_or("").split("released after ").nth(1).and_then(|r| r.split_whitespace().next()).and_then(|x| x.parse::<u64>().ok());
                    freeze_detail.push(json!({"t_s": t, "name": v["name"], "event": "released", "frozen_ms": ms}));
                }
            }
            Some("event") => {
                if t < 0.0 || t >= end + 30.0 { continue; }
                let kind = v["kind"].as_str().unwrap_or("").to_string();
                *kinds.entry(kind.clone()).or_default() += 1;
                let name = v["name"].as_str().unwrap_or("").to_string();
                match kind.as_str() {
                    "grant" => grants.push(json!({"t_s": t, "name": name, "want": v["want"], "granted": v["granted"], "credited": v["credited"],
                        "donors": v["donors"], "wait_ms": v["wait_ms"]})),
                    "grant_denied" => denied += 1,
                    "reclaim_request" => *asked.entry(name).or_default() += v["asked"].as_u64().unwrap_or(0),
                    k if k.starts_with("rule") => rule_events.push(json!({"t_s": t, "kind": k, "rule": v["rule"], "action": v["action"],
                        "target": v["target"], "mib": v["mib"], "free": v["free"], "level": v["level"]})),
                    "proactive_reclaim" => proactive.push(json!({"t_s": t, "source": v["source"], "want": v["want"], "asked": v["asked"],
                        "credited": v["credited"], "donors": v["donors"], "ms": v["ms"]})),
                    _ => {}
                }
            }
            _ => {}
        }
    }
    if samples.is_empty() { return Err(format!("{}: no memgov samples inside the drive", dir.display())); }
    let tot = total as f64;
    let span = integrate(&samples, end, |_| 1.0);
    let mean = |f: &dyn Fn(&Sample) -> f64| integrate(&samples, end, f) / span;
    let work = |x: &Sample| x.private.iter().sum::<u64>() as f64;
    let low_line = tot * LOW_PCT / 100.0;
    let crit_line = tot * CRIT_PCT / 100.0;
    let mut episodes = 0u64;
    let mut below = false;
    for x in &samples {
        let b = (x.free as f64) < low_line;
        if b && !below { episodes += 1; }
        below = b;
    }
    // memory a service holds while it is not doing its job: the surround view outside reversing
    // manoeuvres, the assistant outside answers (its log gives when each answer ended and how long
    // it took, model load included)
    let in_manoeuvre = |t: f64| { let o = t.rem_euclid(CYCLE_S); o >= REVERSE_S && o < REVERSE_S + PARK_S };
    let asst_log = read("workloads/assistant.log").unwrap_or_default();
    let busy: Vec<(f64, f64)> = asst_log.lines().filter(|l| l.starts_with("@@A") && l.contains("total_ms=")).filter_map(|l| {
        let te = (kv(l, "t_ns")? - t0) / 1e9;
        Some((te - kv(l, "total_ms")? / 1000.0, te))
    }).collect();
    let answering = |t: f64| busy.iter().any(|(a, b)| t >= *a && t < *b);
    let sv_idle = integrate(&samples, end, |x| if in_manoeuvre(x.t) { 0.0 } else { x.private[1] as f64 });
    let asst_idle = integrate(&samples, end, |x| if answering(x.t) { 0.0 } else { x.private[3] as f64 });
    // time at LOW or worse and at CRITICAL from the level decisions; the level before the first
    // decision is OK (every run starts with free RAM far above the thresholds)
    let (mut lvl, mut since, mut t_low, mut t_crit, mut ep_low, mut ep_crit) = ("ok".to_string(), 0.0f64, 0.0f64, 0.0f64, 0u64, 0u64);
    let mut episodes_detail: Vec<Value> = vec![];
    let mut ep_start = 0.0f64;
    let mut ep_min_free = u64::MAX;
    for (t, new, free) in levels.iter().chain(std::iter::once(&(end, "end".to_string(), 0u64))) {
        if lvl == "low" || lvl == "critical" { t_low += t - since; }
        if lvl == "critical" { t_crit += t - since; }
        if new != "end" {
            if lvl == "ok" && new != "ok" { ep_low += 1; ep_start = *t; ep_min_free = u64::MAX; }
            if new == "critical" && lvl != "critical" { ep_crit += 1; }
            if new != "ok" && *free > 0 { ep_min_free = ep_min_free.min(*free); }
        }
        if (new == "ok" || new == "end") && lvl != "ok" {
            episodes_detail.push(json!({"start_s": ep_start, "duration_ms": (t - ep_start) * 1000.0, "cycle": (ep_start / CYCLE_S).floor(),
                "offset_s": ep_start.rem_euclid(CYCLE_S), "free_min_bytes": if ep_min_free == u64::MAX { Value::Null } else { json!(ep_min_free) }}));
        }
        lvl = new.clone();
        since = *t;
    }
    let mut per = Map::new();
    for (k, s) in SERVICES.iter().enumerate() {
        per.insert(s.to_string(), json!({
            "mean_mib": mean(&|x: &Sample| x.private[k] as f64) / MIB,
            "peak_mib": samples.iter().map(|x| x.private[k]).max().unwrap_or(0) as f64 / MIB,
        }));
    }
    let first = &samples[0];
    let last = &samples[samples.len() - 1];
    let memgov_cpu_s = last.memgov_cpu_ns.saturating_sub(first.memgov_cpu_ns) as f64 / 1e9;

    // ---- the services' own reports
    let svc = |f: &str| last_json(&read(f).unwrap_or_default());
    let sv = svc("workloads/surround-view.log");
    let nav = last_json(&nav_log);
    let asst = last_json(&asst_log);
    let ota = svc("workloads/ota-agent.log");
    let mut fleet = vec![];
    for leg in 0..(cycles as u32) {
        fleet.push(svc(&format!("workloads/fleet-sync-{leg}.log")));
    }
    let cluster_log = read("workloads/cluster.log").unwrap_or_default();
    let cl = cluster_log.lines().rev().find(|l| l.starts_with("cluster: done")).unwrap_or("");
    let uploaded = fleet.iter().filter(|f| f["uploaded"] == true).count();
    let fs_sum = |k: &str| fleet.iter().map(|f| f[k].as_u64().unwrap_or(0)).sum::<u64>();
    let grant_wait: Vec<u64> = grants.iter().map(|g| g["wait_ms"].as_u64().unwrap_or(0)).collect();
    let credited: u64 = grants.iter().map(|g| g["credited"].as_u64().unwrap_or(0)).sum();
    let reclaimed = |s: &Value| s["reclaim_released_bytes"].as_u64().unwrap_or(0) + s["trimmed_bytes"].as_u64().unwrap_or(0);

    Ok(json!({
        "run": meta["run"], "policy": meta["policy"], "floor_pct": meta["floor_pct"], "carveout_mib": meta["carveout_mib"], "cycles": cycles,
        "static_nav_mib": if meta["policy"] == "static" { meta.get("static_nav_mib").cloned().unwrap_or(json!(1216)) } else { Value::Null },
        "total_bytes": total,
        "memory": {
            "samples": samples.len(), "seconds": span,
            "carveout_mean_mib": mean(&|x: &Sample| x.carve as f64) / MIB,
            "domain_mean_mib": mean(&|x: &Sample| tot - x.carve as f64) / MIB,
            "used_mean_mib": mean(&|x: &Sample| tot - x.free as f64) / MIB,
            "used_peak_mib": samples.iter().map(|x| total.saturating_sub(x.free)).max().unwrap_or(0) as f64 / MIB,
            "free_mean_mib": mean(&|x: &Sample| x.free as f64) / MIB,
            "free_min_mib": samples.iter().map(|x| x.free).min().unwrap_or(0) as f64 / MIB,
            "workloads_mean_mib": mean(&work) / MIB,
            "workloads_peak_mib": samples.iter().map(|x| x.private.iter().sum::<u64>()).max().unwrap_or(0) as f64 / MIB,
            "workloads_gib_s": integrate(&samples, end, work) / MIB / 1024.0,
            "below_low_s": integrate(&samples, end, |x| if (x.free as f64) < low_line { 1.0 } else { 0.0 }),
            "below_critical_s": integrate(&samples, end, |x| if (x.free as f64) < crit_line { 1.0 } else { 0.0 }),
            "samples_below_low_episodes": episodes,
            "pressure_low_or_worse_s": t_low, "pressure_critical_s": t_crit, "pressure_episodes": ep_low, "critical_episodes": ep_crit,
            "pressure_detail": episodes_detail,
            "surround_view_idle_resident_mib_s": sv_idle / MIB,
            "assistant_idle_resident_mib_s": asst_idle / MIB,
            "per_service": per,
        },
        "surround_view": { "manoeuvres": sv["manoeuvres"], "fmvss_ok": sv["fmvss_ok"], "ttff_ms": sv["ttff_ms"], "ttff_max_ms": sv["ttff_max_ms"],
            "admit_wait_ms": sv["admit_wait_ms"], "alloc_fails": sv["alloc_fails"], "frames": sv["frames"], "late": sv["late"], "checksum": sv["checksum"] },
        "nav_maps": { "route_hit_percent": nav["route_hit_percent"], "hit_percent": nav["hit_percent"], "replans": nav["replans"],
            "replan_p50_ms": nav["replan_p50_ms"], "replan_p95_ms": nav["replan_p95_ms"], "replan_max_ms": nav["replan_max_ms"],
            "decode_ms": nav["decode_ms"], "misses": nav["misses"], "accesses": nav["accesses"], "late_frames": nav["late_frames"],
            "mean_cache_mib": nav["mean_cache_bytes"].as_f64().map(|b| b / MIB), "peak_cache_mib": nav["peak_cache_bytes"].as_f64().map(|b| b / MIB),
            "released_on_request_mib": nav["reclaim_released_bytes"].as_f64().map(|b| b / MIB), "trims": nav["trims"],
            "trimmed_mib": nav["trimmed_bytes"].as_f64().map(|b| b / MIB), "alloc_fails": nav["alloc_fails"] },
        "assistant": { "questions": asst["questions"], "cold": asst["cold"], "failed": asst["failed"], "ttft_ms": asst["ttft_ms"],
            "ttft_p50_ms": asst["ttft_p50_ms"], "ttft_max_ms": asst["ttft_max_ms"], "loads": asst["loads"], "loaded_seconds": asst["loaded_seconds"],
            "reclaimed_mib": reclaimed(&asst) as f64 / MIB, "checksum": asst["checksum"] },
        "fleet_sync": { "legs": fleet.len(), "uploaded": uploaded, "attempts": fs_sum("attempts"), "mem_errors": fs_sum("mem_errors"),
            "total_ms": fleet.iter().map(|f| f["total_ms"].clone()).collect::<Vec<_>>(),
            "crc32": fleet.iter().map(|f| f["crc32"].clone()).collect::<Vec<_>>() },
        "ota_agent": { "staging_mib": ota["staging_mib"], "peak_staged_mib": ota["peak_staged_bytes"].as_f64().map(|b| b / MIB),
            "written_bytes": ota["written_bytes"], "segments": ota["segments"], "stall_ms": ota["stall_ms"], "segment_crc32": ota["segment_crc32"] },
        "cluster": { "frames": kv(cl, "frames"), "missed": kv(cl, "missed"), "late": kv(cl, "late"), "alloc_fail": kv(cl, "alloc_fail") },
        "memgov": { "cpu_s": memgov_cpu_s, "cpu_percent_of_one_core": 100.0 * memgov_cpu_s / span,
            "private_peak_mib": samples.iter().map(|x| x.memgov_private).max().unwrap_or(0) as f64 / MIB,
            "grants": grants.len(), "grants_denied": denied, "grant_wait_ms_max": grant_wait.iter().max().copied().unwrap_or(0),
            "grant_credited_mib": credited as f64 / MIB,
            "reclaim_asked_mib": asked.iter().map(|(k, v)| (k.clone(), json!(*v as f64 / MIB))).collect::<Map<String, Value>>(),
            "background_freezes": freezes, "freeze_targets": freeze_targets, "freeze_detail": freeze_detail,
            "rules_fired": rule_events.iter().filter(|e| e["kind"] == "rule_fired").count(),
            "rules_would_fire": rule_events.iter().filter(|e| e["kind"] == "rule_would_fire").count(),
            "proactive_asked_mib": proactive.iter().map(|p| p["asked"].as_f64().unwrap_or(0.0)).sum::<f64>() / MIB,
            "proactive_credited_mib": proactive.iter().map(|p| p["credited"].as_f64().unwrap_or(0.0)).sum::<f64>() / MIB,
            "event_kinds": kinds, "grants_detail": grants, "rule_events": rule_events, "proactive_detail": proactive },
    }))
}

/// One row per memgov sample, exact values: seconds since the drive's t0 (from ns), free bytes,
/// memgov's level, each service's private bytes, memgov's CPU ns.
pub fn timeline_csv(dir: &Path) -> Result<String, String> {
    let read = |p: &str| fs::read_to_string(dir.join(p)).map_err(|e| format!("{}: {}", dir.join(p).display(), e));
    let nav_log = read("workloads/nav-maps.log")?;
    let t0 = drive_t0(&nav_log).ok_or("nav-maps.log: no t0_ns")? as i128;
    let mut out = String::from("t_ns_since_t0,total_bytes,free_bytes,level");
    for s in SERVICES { out.push_str(&format!(",{s}_private_bytes")); }
    out.push_str(",soc-carveout_private_bytes,memgov_cpu_ns,memgov_private_bytes\n");
    for line in read("stream.ndjson")?.lines() {
        let v: Value = match serde_json::from_str(line) { Ok(v) => v, Err(_) => continue };
        if v["type"] != "sample" { continue; }
        let t = v["t_ns"].as_u64().unwrap_or(0) as i128 - t0;
        let mut p = [0u64; 6];
        let mut carve = 0u64;
        for pr in v["procs"].as_array().into_iter().flatten() {
            if let Some(k) = SERVICES.iter().position(|s| Some(*s) == pr["name"].as_str()) { p[k] += pr["private"].as_u64().unwrap_or(0); }
            if pr["name"] == "soc-carveout" { carve += pr["private"].as_u64().unwrap_or(0); }
        }
        out.push_str(&format!("{t},{},{},{}", v["total"].as_u64().unwrap_or(0), v["free"].as_u64().unwrap_or(0), v["level"].as_str().unwrap_or("")));
        for x in p { out.push_str(&format!(",{x}")); }
        out.push_str(&format!(",{carve},{},{}\n", v["memgov"]["cpu_ns"].as_u64().unwrap_or(0), v["memgov"]["private"].as_u64().unwrap_or(0)));
    }
    Ok(out)
}

fn f(v: &Value, d: usize) -> String {
    match v {
        Value::Null => "-".into(),
        Value::Number(n) => n.as_f64().map(|x| format!("{:.d$}", if x == 0.0 { 0.0 } else { x })).unwrap_or_else(|| n.to_string()),
        Value::Array(a) => a.iter().map(|x| f(x, d)).collect::<Vec<_>>().join(" "),
        other => other.to_string().trim_matches('"').to_string(),
    }
}

pub fn markdown(rows: &[Value]) -> String {
    let fields: &[(&str, &str, usize)] = &[
        ("policy", "/policy", 0), ("carve-out MiB", "/carveout_mib", 0), ("nav floor %", "/floor_pct", 0), ("static map cache MiB", "/static_nav_mib", 0),
        ("RAM in use, mean MiB", "/memory/used_mean_mib", 0), ("RAM in use, peak MiB", "/memory/used_peak_mib", 0),
        ("workloads, mean MiB", "/memory/workloads_mean_mib", 0), ("workloads, peak MiB", "/memory/workloads_peak_mib", 0),
        ("free RAM, min MiB (2 Hz samples)", "/memory/free_min_mib", 0),
        ("pressure episodes (LOW or worse)", "/memory/pressure_episodes", 0), ("time at LOW or worse, s", "/memory/pressure_low_or_worse_s", 3),
        ("CRITICAL episodes", "/memory/critical_episodes", 0), ("time at CRITICAL, s", "/memory/pressure_critical_s", 3),
        ("samples below LOW (2 Hz), s", "/memory/below_low_s", 1),
        ("surround view idle-resident MiB·s", "/memory/surround_view_idle_resident_mib_s", 0),
        ("assistant idle-resident MiB·s", "/memory/assistant_idle_resident_mib_s", 0),
        ("nav-maps mean MiB", "/memory/per_service/nav-maps/mean_mib", 0), ("assistant mean MiB", "/memory/per_service/assistant/mean_mib", 0),
        ("surround-view mean MiB", "/memory/per_service/surround-view/mean_mib", 0), ("ota-agent peak MiB", "/memory/per_service/ota-agent/peak_mib", 0),
        ("fleet-sync peak MiB", "/memory/per_service/fleet-sync/peak_mib", 0),
        ("surround view FMVSS ok / manoeuvres", "/surround_view/fmvss_ok", 0), ("manoeuvres", "/surround_view/manoeuvres", 0),
        ("time to first frame, max ms", "/surround_view/ttff_max_ms", 0), ("surround view admission wait ms", "/surround_view/admit_wait_ms", 0),
        ("nav re-plan tile hits %", "/nav_maps/route_hit_percent", 1), ("nav re-plan p95 ms", "/nav_maps/replan_p95_ms", 0),
        ("nav decode CPU ms", "/nav_maps/decode_ms", 0), ("nav released on request MiB", "/nav_maps/released_on_request_mib", 0),
        ("nav trimmed on LOW MiB", "/nav_maps/trimmed_mib", 0),
        ("assistant cold starts / questions", "/assistant/cold", 0), ("questions", "/assistant/questions", 0),
        ("assistant TTFT max ms", "/assistant/ttft_max_ms", 0), ("assistant failed", "/assistant/failed", 0),
        ("fleet-sync uploaded / legs", "/fleet_sync/uploaded", 0), ("legs", "/fleet_sync/legs", 0),
        ("fleet-sync memory errors", "/fleet_sync/mem_errors", 0),
        ("OTA staging peak MiB", "/ota_agent/peak_staged_mib", 0), ("OTA bytes written", "/ota_agent/written_bytes", 0),
        ("cluster missed frames", "/cluster/missed", 0),
        ("memgov CPU % of one core", "/memgov/cpu_percent_of_one_core", 3), ("memgov private peak MiB", "/memgov/private_peak_mib", 1),
        ("grants", "/memgov/grants", 0), ("grants denied", "/memgov/grants_denied", 0), ("grant wait max ms", "/memgov/grant_wait_ms_max", 0),
        ("reclaim credited to grants MiB", "/memgov/grant_credited_mib", 0), ("background freezes", "/memgov/background_freezes", 0),
        ("learned rules fired", "/memgov/rules_fired", 0), ("rules in shadow that would fire", "/memgov/rules_would_fire", 0),
        ("proactive reclaim credited MiB", "/memgov/proactive_credited_mib", 0),
    ];
    let mut s = String::from("| metric |");
    for r in rows { s.push_str(&format!(" {} |", f(&r["run"], 0))); }
    s.push_str("\n|---|");
    for _ in rows { s.push_str("---:|"); }
    s.push('\n');
    for (label, ptr, d) in fields {
        s.push_str(&format!("| {label} |"));
        for r in rows { s.push_str(&format!(" {} |", f(r.pointer(ptr).unwrap_or(&Value::Null), *d))); }
        s.push('\n');
    }
    s
}

pub fn command(raw: &[String]) -> i32 {
    let dirs: Vec<&String> = raw.iter().skip(2).filter(|x| !x.starts_with("--")).collect();
    if dirs.is_empty() {
        eprintln!("usage: memgov-studio sdv-report <run dir>... [--json]");
        return 2;
    }
    let as_json = raw.iter().any(|x| x == "--json");
    let mut rows = vec![];
    let mut ok = true;
    for d in dirs {
        let p = Path::new(d);
        match analyse(p) {
            Ok(v) => {
                let _ = fs::write(p.join("summary.json"), serde_json::to_string_pretty(&v).unwrap_or_default());
                if let Ok(csv) = timeline_csv(p) { let _ = fs::write(p.join("timeline.csv"), csv); }
                rows.push(v);
            }
            Err(e) => { eprintln!("sdv-report: {e}"); ok = false; }
        }
    }
    if as_json { println!("{}", serde_json::to_string_pretty(&rows).unwrap_or_default()); } else { print!("{}", markdown(&rows)); }
    if ok { 0 } else { 1 }
}
