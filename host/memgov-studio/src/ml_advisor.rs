//! Adaptive ML advisor: strictly causal online Hedge ensemble + per-program signatures +
//! system-wide free-RAM drawdown tracker.
//!
//! Runs 100% locally with zero cloud or external ML dependencies (`memgov-studio advisor-ml`) and
//! plugs directly into the top rung of the fallback ladder (`advisor.rs`).
//!
//! Why it exists:
//!   The baseline policy simulator (`optimizer.rs`) extrapolates every growing process linearly for
//!   30 s (`current + slope * t`) using a strict 10 s three-thirds slope gate, and assumes
//!   non-private memory (`other = used - managed`, e.g. `/dev/shmem`, kernel/page cache, newly
//!   starting workloads) stays constant. On real QNX sessions that creates two distinct error modes:
//!     1. Dangerous optimistic under-prediction when `/dev/shmem` or new ramps drain free RAM
//!        faster than the 10 s private-memory slope gate detects (`cockpit`, `ota-under-load`,
//!        `shm-gap`).
//!     2. Pessimistic overshoot when bounded caches or periodic bursts are extrapolated linearly
//!        for 30 s (`bursty-apps`, `fallback-drill`, `slow-growth`).
//!
//! How it works (strictly causal — zero future leakage):
//!   1. `ProfileBank` tracks per-executable-name online signatures (seen peak, drops/oscillations,
//!      sustained leak streaks) and short-horizon (4 s) per-PID velocity.
//!   2. `FreeTracker` tracks causal system-wide `obs.free` drawdown velocity (4–6 s) and separates
//!      unmodeled drawdown (e.g. `/dev/shmem` or launch bursts) from already-modeled private growth.
//!   3. Four causal experts forecast `min_free` and per-process demand over `1..=H`:
//!        - `linear_ramp`:     baseline `Model::want(t)` (zero-degradation anchor for steady leaks)
//!        - `damped_profile`:  saturating exponential ramp + `ProfileBank` bounded-wave envelope
//!        - `fast_velocity`:   short-window (4 s) per-process velocity (catches ramp onset early)
//!        - `system_drawdown`: `fast_velocity` + causal unmodeled system/SHM free-RAM drawdown
//!   4. A causal 8 s feedback queue evaluates realized `min_free` once each window elapses and
//!      updates expert weights via multiplicative Hedge weights (1.25x asymmetric penalty on
//!      optimistic under-prediction, 3% exploration floor) plus a bounded causal residual tracker.

use crate::advisor;
use crate::optimizer::{self, Class, Model, Observation, Plan, Settings, SimResult, MIB};
use crate::session;
use serde_json::{json, Value};
use std::collections::{HashMap, VecDeque};
use std::io::{BufRead, Write};
use std::path::Path;

pub const EXPERT_NAMES: [&str; 4] = ["linear_ramp", "damped_profile", "fast_velocity", "system_drawdown"];
const MIN_WEIGHT: f64 = 0.03;
const HEDGE_ETA: f64 = 2.0;
const EVAL_HORIZON_S: f64 = 8.0;

#[derive(Clone, Debug, Default)]
pub struct ProgramProfile {
    pub seen_peak: f64,
    pub drops: u32,
    pub sustained_ticks: u32,
    pub observations: u32,
}

#[derive(Clone, Debug, Default)]
pub struct ProfileBank {
    pub profiles: HashMap<String, ProgramProfile>,
    pid_peak: HashMap<i64, f64>,
    pid_hist: HashMap<i64, VecDeque<(f64, f64)>>,
}

impl ProfileBank {
    pub fn update(&mut self, t_s: f64, ms: &[Model]) {
        for m in ms {
            if m.class == Class::Unmanaged {
                continue;
            }
            let entry = self.profiles.entry(m.name.clone()).or_default();
            entry.observations += 1;
            let p_peak = self.pid_peak.entry(m.pid).or_insert(m.current);
            if m.current > *p_peak {
                *p_peak = m.current;
            }
            if m.peak > *p_peak {
                *p_peak = m.peak;
            }
            if *p_peak > entry.seen_peak {
                entry.seen_peak = *p_peak;
            }
            let hist = self.pid_hist.entry(m.pid).or_default();
            if let Some(&(_, prev)) = hist.back() {
                if prev - m.current > 16.0 * MIB {
                    entry.drops += 1;
                    entry.sustained_ticks = 0;
                }
            }
            hist.push_back((t_s, m.current));
            while let Some(&(old_t, _)) = hist.front() {
                if t_s - old_t > 12.0 || hist.len() > 24 {
                    hist.pop_front();
                } else {
                    break;
                }
            }
            if m.slope > MIB {
                entry.sustained_ticks = entry.sustained_ticks.saturating_add(1);
            } else {
                entry.sustained_ticks = entry.sustained_ticks.saturating_sub(1);
            }
        }
    }

    /// Causal short-window (2..5 s) sustained positive growth velocity for a PID, in bytes/s.
    /// Requires growth in both halves of the window so a single-step cache fill does not explode.
    pub fn fast_slope(&self, pid: i64, now_s: f64) -> f64 {
        let Some(hist) = self.pid_hist.get(&pid) else { return 0.0 };
        if hist.len() < 3 {
            return 0.0;
        }
        let &(t2, v2) = hist.back().unwrap();
        let target_t = now_s - 4.5;
        let start_idx = hist.iter().position(|&(t, _)| t >= target_t).unwrap_or(0);
        if hist.len() - start_idx < 3 {
            return 0.0;
        }
        let (t0, v0) = hist[start_idx];
        let mid_idx = start_idx + (hist.len() - 1 - start_idx) / 2;
        let (_, v1) = hist[mid_idx];
        let dt = t2 - t0;
        if dt < 1.5 || v1 <= v0 + 0.5 * MIB || v2 <= v1 + 0.5 * MIB {
            return 0.0;
        }
        ((v2 - v0) / dt).max(0.0)
    }

    pub fn get(&self, name: &str) -> Option<&ProgramProfile> {
        self.profiles.get(name)
    }
}

#[derive(Clone, Debug)]
struct PendingEval {
    t_s: f64,
    eval_end_s: f64,
    pred_min_free: [f64; 4],
    ensemble_pred: f64,
    realized_min_free: f64,
}

#[derive(Clone, Debug)]
pub struct MlForecaster {
    pub weights: [f64; 4],
    pub bank: ProfileBank,
    free_hist: VecDeque<(f64, f64, f64)>, // (t_s, free_bytes, managed_sum_bytes)
    pending: VecDeque<PendingEval>,
    t0_ns: Option<u64>,
    pub updates: u32,
    pub online_abs_err_linear: f64,
    pub online_abs_err_ml: f64,
    /// Causal EWMA of realized optimistic residual (pred_free - actual_free) over the 8 s window.
    pub residual_ema_bytes: f64,
}

impl Default for MlForecaster {
    fn default() -> Self {
        Self::new()
    }
}

impl MlForecaster {
    pub fn new() -> Self {
        Self {
            weights: [0.30, 0.20, 0.25, 0.25],
            bank: ProfileBank::default(),
            free_hist: VecDeque::new(),
            pending: VecDeque::new(),
            t0_ns: None,
            updates: 0,
            online_abs_err_linear: 0.0,
            online_abs_err_ml: 0.0,
            residual_ema_bytes: 0.0,
        }
    }

    fn t_sec(&mut self, t_ns: u64) -> f64 {
        let t0 = *self.t0_ns.get_or_insert(t_ns);
        t_ns.saturating_sub(t0) as f64 / 1e9
    }

    /// Causal system-wide `other` (unmodeled: `/dev/shmem`, kernel, launch bursts) growth rate
    /// in bytes/s over the last 4..6 s.
    fn unmodeled_drop_bps(&self, now_s: f64) -> f64 {
        if self.free_hist.len() < 2 {
            return 0.0;
        }
        let &(t1, f1, m1) = self.free_hist.back().unwrap();
        let target_t = now_s - 5.0;
        let &(t0, f0, m0) = self.free_hist.iter().find(|&&(t, _, _)| t >= target_t).unwrap_or_else(|| self.free_hist.front().unwrap());
        let dt = t1 - t0;
        if dt < 0.8 {
            return 0.0;
        }
        let free_drop = (f0 - f1).max(0.0);
        let managed_grow = (m1 - m0).max(0.0);
        // Only the portion of free-RAM drop NOT already accounted for by managed private growth.
        ((free_drop - managed_grow).max(0.0)) / dt
    }

    /// Total causal free-RAM drop rate over the last 4..6 s (bytes/s).
    fn total_free_drop_bps(&self, now_s: f64) -> f64 {
        if self.free_hist.len() < 2 {
            return 0.0;
        }
        let &(t1, f1, _) = self.free_hist.back().unwrap();
        let target_t = now_s - 5.0;
        let &(t0, f0, _) = self.free_hist.iter().find(|&&(t, _, _)| t >= target_t).unwrap_or_else(|| self.free_hist.front().unwrap());
        let dt = t1 - t0;
        if dt < 0.8 {
            return 0.0;
        }
        ((f0 - f1) / dt).max(0.0)
    }

    pub fn observe_free(&mut self, t_ns: u64, total: u64, free: u64, managed_sum: f64) -> f64 {
        let t_s = self.t_sec(t_ns);
        let free_f = free as f64;
        self.free_hist.push_back((t_s, free_f, managed_sum));
        while let Some(&(old_t, _, _)) = self.free_hist.front() {
            if t_s - old_t > 12.0 || self.free_hist.len() > 24 {
                self.free_hist.pop_front();
            } else {
                break;
            }
        }
        for p in &mut self.pending {
            if t_s > p.t_s && t_s <= p.eval_end_s {
                p.realized_min_free = p.realized_min_free.min(free_f);
            }
        }
        let scale = (0.08 * total as f64).max(48.0 * MIB);
        while let Some(front) = self.pending.front() {
            if t_s < front.eval_end_s {
                break;
            }
            let done = self.pending.pop_front().unwrap();
            let actual = done.realized_min_free;
            self.updates += 1;
            self.online_abs_err_linear += (done.pred_min_free[0] - actual).abs();
            self.online_abs_err_ml += (done.ensemble_pred - actual).abs();
            // Track causal signed residual (positive = we were optimistic / actual free was lower).
            let res = (done.ensemble_pred - actual).clamp(-0.35 * total as f64, 0.35 * total as f64);
            self.residual_ema_bytes = 0.70 * self.residual_ema_bytes + 0.30 * res;
            for (e, &pred) in done.pred_min_free.iter().enumerate() {
                let err = pred - actual;
                let asym = if err > 0.0 { 1.25 } else { 1.0 };
                let loss = ((err.abs() / scale) * asym).min(4.0);
                self.weights[e] *= (-HEDGE_ETA * loss).exp();
            }
            self.renormalize();
        }
        t_s
    }

    fn renormalize(&mut self) {
        let sum: f64 = self.weights.iter().sum();
        if sum <= 0.0 || !sum.is_finite() {
            self.weights = [0.30, 0.20, 0.25, 0.25];
            return;
        }
        for w in &mut self.weights {
            *w = (*w / sum).max(MIN_WEIGHT);
        }
        let sum2: f64 = self.weights.iter().sum();
        for w in &mut self.weights {
            *w /= sum2;
        }
    }

    /// Computes per-expert demand curves `[expert][model_idx][step - 1]` and per-expert unmodeled
    /// system/SHM drawdown `[expert][step - 1]` for `1..=horizon_s`.
    pub fn expert_forecasts(&self, now_s: f64, obs: &Observation, ms: &[Model], horizon_s: u32) -> ([Vec<Vec<f64>>; 4], [Vec<f64>; 4]) {
        let h = horizon_s.max(1) as usize;
        let mut trajs: [Vec<Vec<f64>>; 4] = [Vec::with_capacity(ms.len()), Vec::with_capacity(ms.len()), Vec::with_capacity(ms.len()), Vec::with_capacity(ms.len())];
        let mut extra_drop: [Vec<f64>; 4] = [vec![0.0; h], vec![0.0; h], vec![0.0; h], vec![0.0; h]];

        let unmodeled_bps = self.unmodeled_drop_bps(now_s);
        let total_drop_bps = self.total_free_drop_bps(now_s);
        let free_f = obs.free as f64;

        for m in ms {
            let prof = self.bank.get(&m.name);
            let fslope = self.bank.fast_slope(m.pid, now_s);
            let mut e0 = Vec::with_capacity(h);
            let mut e1 = Vec::with_capacity(h);
            let mut e2 = Vec::with_capacity(h);
            let mut e3 = Vec::with_capacity(h);
            for step in 1..=h {
                let t = step as f64;
                // Expert 0: baseline linear ramp + spiky peak floor
                e0.push(m.want(t));
                // Expert 1: damped profile-aware curve (prevents linear overshoot on bounded/periodic bursts)
                let damped = if let Some(p) = prof {
                    if p.drops > 0 {
                        let target = (0.90 * p.seen_peak.max(m.peak)).max(m.current);
                        m.current + (target - m.current) * (1.0 - (-t / 8.0).exp())
                    } else if p.sustained_ticks >= 4 {
                        m.want(t)
                    } else {
                        let tau = 10.0;
                        m.current + m.slope * tau * (1.0 - (-t / tau).exp())
                    }
                } else {
                    let tau = 10.0;
                    m.current + m.slope * tau * (1.0 - (-t / tau).exp())
                };
                e1.push(damped);
                // Expert 2: fast short-window sustained velocity (catches new ramps earlier than 10s gate)
                let eff_slope = m.slope.max(fslope);
                let fast = if m.slope > MIB {
                    m.want(t)
                } else {
                    let tau_fast = 10.0;
                    let delta = (eff_slope * tau_fast * (1.0 - (-t / tau_fast).exp())).min(0.35 * free_f);
                    let proj = m.current + delta;
                    if m.peak - m.current > 32.0 * MIB {
                        proj.max(m.peak)
                    } else {
                        proj
                    }
                };
                e2.push(fast);
                // Expert 3: fast velocity + profile burst recall (paired with unmodeled system drawdown below)
                let sig = if let Some(p) = prof {
                    if p.seen_peak > m.current + 16.0 * MIB && eff_slope > 0.5 * MIB {
                        fast.max(p.seen_peak)
                    } else {
                        fast
                    }
                } else {
                    fast
                };
                e3.push(sig);
            }
            trajs[0].push(e0);
            trajs[1].push(e1);
            trajs[2].push(e2);
            trajs[3].push(e3);
        }

        // Expert 3 accounts for unmodeled system/SHM free-RAM drawdown (e.g. /dev/shmem in shm-gap
        // or rapid multi-process startup waves in cockpit/ota-under-load) with saturating horizon tau=22s.
        let modeled_fast_bps: f64 = ms.iter().map(|m| m.slope.max(self.bank.fast_slope(m.pid, now_s))).sum();
        let residual_drop_bps = (total_drop_bps - modeled_fast_bps).max(unmodeled_bps);
        for step in 1..=h {
            let t = step as f64;
            let tau = 22.0;
            let drop = (residual_drop_bps * tau * (1.0 - (-t / tau).exp())).min(0.85 * free_f);
            extra_drop[3][step - 1] = drop;
        }

        (trajs, extra_drop)
    }

    pub fn combine(&self, trajs: &[Vec<Vec<f64>>; 4], extra_drop: &[Vec<f64>; 4], n_models: usize, horizon_s: u32) -> (Vec<Vec<f64>>, Vec<f64>) {
        let h = horizon_s.max(1) as usize;
        let mut combined = vec![vec![0.0f64; h]; n_models];
        let mut combined_drop = vec![0.0f64; h];
        for i in 0..n_models {
            for s in 0..h {
                combined[i][s] = self.weights[0] * trajs[0][i][s]
                    + self.weights[1] * trajs[1][i][s]
                    + self.weights[2] * trajs[2][i][s]
                    + self.weights[3] * trajs[3][i][s];
            }
        }
        // Include causal positive residual correction when the ensemble has been systematically optimistic
        // (only when residual > 16 MiB so quiet/exact workloads stay untouched).
        let bias_guard = (self.residual_ema_bytes - 16.0 * MIB).max(0.0);
        for s in 0..h {
            let t = (s + 1) as f64;
            let frac = (t / (EVAL_HORIZON_S.max(1.0))).min(1.5);
            combined_drop[s] = self.weights[0] * extra_drop[0][s]
                + self.weights[1] * extra_drop[1][s]
                + self.weights[2] * extra_drop[2][s]
                + self.weights[3] * extra_drop[3][s]
                + 0.25 * bias_guard * frac;
        }
        (combined, combined_drop)
    }

    fn simulate_with_drop(obs: &Observation, ms: &[Model], wants: &[Vec<f64>], extra_drop: &[f64], plan: &Plan, cfg: &Settings, current: &Plan) -> SimResult {
        let mut sim = optimizer::simulate_trajectories(obs, ms, wants, plan, cfg, current);
        let max_drop = extra_drop.iter().copied().fold(0.0f64, f64::max);
        if max_drop > 0.0 {
            sim.min_free = (sim.min_free - max_drop).max(0.0);
            let extra_shortfall: f64 = extra_drop
                .iter()
                .map(|&d| ((cfg.reserve_bytes - (sim.min_free.max(0.0))).min(d) / MIB).max(0.0))
                .sum();
            sim.cost += optimizer::W_RESERVE * extra_shortfall;
        }
        sim
    }

    /// Strictly causal step: updates realized feedback + profiles + returns combined trajectories
    /// and combined unmodeled system drawdown.
    pub fn step(&mut self, obs: &Observation, ms: &[Model], cfg: &Settings) -> (Vec<Vec<f64>>, Vec<f64>) {
        let managed_sum: f64 = ms.iter().map(|m| m.current).sum();
        let t_s = self.observe_free(obs.t_ns, obs.total, obs.free, managed_sum);
        self.bank.update(t_s, ms);
        let (trajs, drops) = self.expert_forecasts(t_s, obs, ms, cfg.horizon_s);
        let (combined, combined_drop) = self.combine(&trajs, &drops, ms.len(), cfg.horizon_s);

        let short_cfg = Settings { horizon_s: EVAL_HORIZON_S as u32, reserve_bytes: cfg.reserve_bytes };
        let current = Plan::keep(obs.tier_normal, obs.tier_background);
        let mut pred_short = [0.0f64; 4];
        for e in 0..4 {
            let short_drop = &drops[e][..(EVAL_HORIZON_S as usize).min(drops[e].len())];
            pred_short[e] = Self::simulate_with_drop(obs, ms, &trajs[e], short_drop, &current, &short_cfg, &current).min_free;
        }
        let short_comb_drop = &combined_drop[..(EVAL_HORIZON_S as usize).min(combined_drop.len())];
        let ensemble_short = Self::simulate_with_drop(obs, ms, &combined, short_comb_drop, &current, &short_cfg, &current).min_free;

        self.pending.push_back(PendingEval {
            t_s,
            eval_end_s: t_s + EVAL_HORIZON_S,
            pred_min_free: pred_short,
            ensemble_pred: ensemble_short,
            realized_min_free: obs.free as f64,
        });
        while self.pending.len() > 256 {
            self.pending.pop_front();
        }
        (combined, combined_drop)
    }

    pub fn dominant_expert(&self) -> (&'static str, f64) {
        let mut best_i = 0;
        for i in 1..4 {
            if self.weights[i] > self.weights[best_i] {
                best_i = i;
            }
        }
        (EXPERT_NAMES[best_i], self.weights[best_i])
    }

    /// Proposes a valid plan scored against the adaptive trajectory ensemble + unmodeled drawdown.
    pub fn propose(&mut self, obs: &Observation, ms: &[Model], cfg: &Settings) -> (Plan, SimResult, SimResult, String) {
        let (combined, combined_drop) = self.step(obs, ms, cfg);
        let max_drop = combined_drop.iter().copied().fold(0.0f64, f64::max);
        // Protect the reserve proactively against predicted unmodeled SHM / launch drawdown.
        let eff_cfg = Settings { horizon_s: cfg.horizon_s, reserve_bytes: cfg.reserve_bytes + max_drop };
        let current = Plan::keep(obs.tier_normal, obs.tier_background);
        let cur_res = Self::simulate_with_drop(obs, ms, &combined, &combined_drop, &current, &eff_cfg, &current);
        let mut best = current.clone();
        let mut best_res = cur_res.clone();

        let grid = |b: (u32, u32), step: u32, cur: u32| {
            let mut v = vec![cur];
            let mut x = b.0;
            while x <= b.1 {
                if !v.contains(&x) {
                    v.push(x);
                }
                x += step;
            }
            if !v.contains(&b.1) {
                v.push(b.1);
            }
            v
        };
        let n_grid = grid(obs.bounds_normal, 25, obs.tier_normal);
        let b_grid = grid(obs.bounds_background, 25, obs.tier_background);
        let mut freezable: Vec<usize> = ms
            .iter()
            .enumerate()
            .filter(|(_, m)| m.cappable() && m.class == Class::Background && m.cap == 0.0 && (m.freezable || combined[0..0].is_empty()))
            .filter(|(i, m)| m.freezable || (combined[*i].last().copied().unwrap_or(m.current) - m.current > 15.0 * MIB))
            .map(|(i, _)| i)
            .collect();
        freezable.sort_by(|&a, &b| {
            let ga = combined[a].last().copied().unwrap_or(ms[a].current) - ms[a].current;
            let gb = combined[b].last().copied().unwrap_or(ms[b].current) - ms[b].current;
            gb.total_cmp(&ga)
        });
        freezable.truncate(3);
        let release: Vec<(i64, u64)> = ms.iter().filter(|m| m.cap > 0.0 && m.cap_reason == "remote" && !m.pinned()).map(|m| (m.pid, 0u64)).collect();

        let mut try_plan = |p: Plan| {
            if advisor::validate(obs, ms, &p).is_err() {
                return;
            }
            let r = Self::simulate_with_drop(obs, ms, &combined, &combined_drop, &p, &eff_cfg, &current);
            if r.cost + 1e-6 < best_res.cost {
                best = p;
                best_res = r;
            }
        };

        for &tn in &n_grid {
            for &tb in &b_grid {
                for mask in 0..(1usize << freezable.len()) {
                    let mut caps: Vec<(i64, u64)> = Vec::new();
                    for (bit, &idx) in freezable.iter().enumerate() {
                        if mask & (1 << bit) != 0 {
                            let cap = ((ms[idx].current + 2.0 * MIB).max(4.0 * MIB)) as u64;
                            caps.push((ms[idx].pid, cap));
                        }
                    }
                    try_plan(Plan { tier_normal: tn, tier_background: tb, caps });
                }
                if !release.is_empty() {
                    try_plan(Plan { tier_normal: tn, tier_background: tb, caps: release.clone() });
                }
            }
        }

        let (top_name, top_w) = self.dominant_expert();
        let mae_note = if self.updates > 0 {
            let ml_mae = (self.online_abs_err_ml / self.updates as f64) / MIB;
            let lin_mae = (self.online_abs_err_linear / self.updates as f64) / MIB;
            format!("; online 8s MAE {:.1} vs linear {:.1} MiB ({} updates)", ml_mae, lin_mae, self.updates)
        } else {
            "; warming up online Hedge weights".to_string()
        };
        let explanation = format!(
            "Adaptive ML (Hedge top={top_name} {:.0}%, {} profiles{mae_note}): predicted min_free {:.0} MiB (current {:.0} MiB)",
            top_w * 100.0,
            self.bank.profiles.len(),
            best_res.min_free / MIB,
            cur_res.min_free / MIB,
        );
        (best, cur_res, best_res, explanation)
    }
}

/// `memgov-studio advisor-ml`: speaks the exact NDJSON stdin/stdout advisor protocol.
pub fn run_ml() {
    let stdin = std::io::stdin();
    let mut out = std::io::stdout();
    let mut hang = false;
    let mut forecaster = MlForecaster::new();
    for line in stdin.lock().lines().map_while(Result::ok) {
        let Ok(v) = serde_json::from_str::<Value>(&line) else { continue };
        match v.get("type").and_then(Value::as_str) {
            Some("fault") => hang = v.get("kind").and_then(Value::as_str) == Some("hang"),
            Some("observation") if !hang => {
                let b = |k: &str, d: (u32, u32)| {
                    v["bounds"][k].as_array().and_then(|a| Some((a.first()?.as_u64()? as u32, a.get(1)?.as_u64()? as u32))).unwrap_or(d)
                };
                let obs = Observation {
                    t_ns: v["t_ns"].as_u64().unwrap_or(0),
                    total: v["total"].as_u64().unwrap_or(0),
                    free: v["free"].as_u64().unwrap_or(0),
                    tier_normal: v["tiers"]["normal"].as_u64().unwrap_or(900) as u32,
                    tier_background: v["tiers"]["background"].as_u64().unwrap_or(750) as u32,
                    bounds_normal: b("normal", (850, 950)),
                    bounds_background: b("background", (600, 850)),
                    dry_run: false,
                    crit_exit_pct: None,
                    procs: vec![],
                };
                let ms: Vec<Model> = v["models"].as_array().into_iter().flatten().filter_map(Model::from_json).collect();
                let cfg = Settings {
                    horizon_s: v["horizon_s"].as_u64().unwrap_or(30) as u32,
                    reserve_bytes: v["reserve"].as_f64().unwrap_or(128.0 * MIB),
                };
                let (plan, _cur, _best, explanation) = forecaster.propose(&obs, &ms, &cfg);
                let _ = writeln!(out, "{}", json!({"type": "plan", "plan": plan.to_json(), "explanation": explanation}));
                let _ = out.flush();
            }
            _ => {}
        }
    }
}

#[derive(Default, Clone, Debug)]
pub struct ForecastStats {
    pub count: usize,
    pub mae_mib: f64,
    pub rmse_mib: f64,
    pub mean_bias_mib: f64,
    pub optimistic_pct: f64,
    pub pessimistic_pct: f64,
}

fn summarize_errors(errs_bytes: &[f64]) -> ForecastStats {
    if errs_bytes.is_empty() {
        return ForecastStats::default();
    }
    let n = errs_bytes.len() as f64;
    let mut sum_abs = 0.0;
    let mut sum_sq = 0.0;
    let mut sum_signed = 0.0;
    let mut opt = 0usize;
    let mut pess = 0usize;
    for &e in errs_bytes {
        let m = e / MIB;
        sum_abs += m.abs();
        sum_sq += m * m;
        sum_signed += m;
        if m > 1.0 {
            opt += 1;
        } else if m < -1.0 {
            pess += 1;
        }
    }
    ForecastStats {
        count: errs_bytes.len(),
        mae_mib: sum_abs / n,
        rmse_mib: (sum_sq / n).sqrt(),
        mean_bias_mib: sum_signed / n,
        optimistic_pct: 100.0 * opt as f64 / n,
        pessimistic_pct: 100.0 * pess as f64 / n,
    }
}

/// Strictly causal 30 s `min_free` forecast benchmark on a single recorded session directory.
pub fn eval_session(dir: &Path) -> Result<Value, String> {
    let lines = session::read_stream(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    let recs: Vec<Value> = lines.iter().filter_map(|l| serde_json::from_str(l).ok()).collect();
    let start = recs.iter().find(|r| r["type"] == "event" && r["kind"] == "start");
    let samples: Vec<&Value> = recs.iter().filter(|r| r["type"] == "sample").collect();
    if samples.len() < 10 {
        return Err(format!("{}: too few samples ({})", dir.display(), samples.len()));
    }
    let t_last = samples.last().and_then(|s| s["t_ns"].as_u64()).unwrap_or(0);
    let horizon_s = 30u32;
    let horizon_ns = (horizon_s as u64).saturating_mul(1_000_000_000);
    let mut forecaster = MlForecaster::new();
    let mut lin_errs: Vec<f64> = Vec::new();
    let mut ml_errs: Vec<f64> = Vec::new();
    let mut last_eval_t: u64 = 0;

    for idx in 5..samples.len() {
        let t = samples[idx]["t_ns"].as_u64().unwrap_or(0);
        if last_eval_t > 0 && t.saturating_sub(last_eval_t) < 950_000_000 {
            continue;
        }
        last_eval_t = t;
        let Some(obs) = optimizer::observe(&samples[..=idx], start, 60.0) else { continue };
        let ms = optimizer::models(&obs);
        let cfg = Settings { horizon_s, reserve_bytes: obs.reserve(128.0 * MIB) };
        let (combined, combined_drop) = forecaster.step(&obs, &ms, &cfg);
        if t == 0 || t.saturating_add(horizon_ns) > t_last {
            continue;
        }
        let actual = samples[idx + 1..]
            .iter()
            .take_while(|s| s["t_ns"].as_u64().unwrap_or(0) <= t + horizon_ns)
            .filter_map(|s| s["free"].as_u64())
            .min();
        let Some(actual) = actual else { continue };
        let current = Plan::keep(obs.tier_normal, obs.tier_background);
        let lin_pred = optimizer::simulate(&obs, &ms, &current, &cfg, &current).min_free;
        let ml_pred = MlForecaster::simulate_with_drop(&obs, &ms, &combined, &combined_drop, &current, &cfg, &current).min_free;
        lin_errs.push(lin_pred - actual as f64);
        ml_errs.push(ml_pred - actual as f64);
    }

    let lin = summarize_errors(&lin_errs);
    let ml = summarize_errors(&ml_errs);
    let reduction_pct = if lin.mae_mib > 1e-6 {
        100.0 * (lin.mae_mib - ml.mae_mib) / lin.mae_mib
    } else {
        0.0
    };
    let label = dir.file_name().and_then(|s| s.to_str()).unwrap_or("session");
    Ok(json!({
        "session": label,
        "windows": lin.count,
        "linear": {"mae_mib": (lin.mae_mib * 10.0).round() / 10.0, "rmse_mib": (lin.rmse_mib * 10.0).round() / 10.0, "bias_mib": (lin.mean_bias_mib * 10.0).round() / 10.0, "optimistic_pct": (lin.optimistic_pct * 10.0).round() / 10.0, "pessimistic_pct": (lin.pessimistic_pct * 10.0).round() / 10.0},
        "ml": {"mae_mib": (ml.mae_mib * 10.0).round() / 10.0, "rmse_mib": (ml.rmse_mib * 10.0).round() / 10.0, "bias_mib": (ml.mean_bias_mib * 10.0).round() / 10.0, "optimistic_pct": (ml.optimistic_pct * 10.0).round() / 10.0, "pessimistic_pct": (ml.pessimistic_pct * 10.0).round() / 10.0},
        "mae_reduction_pct": (reduction_pct * 10.0).round() / 10.0,
        "final_weights": {
            "linear_ramp": (forecaster.weights[0] * 1000.0).round() / 1000.0,
            "damped_profile": (forecaster.weights[1] * 1000.0).round() / 1000.0,
            "fast_velocity": (forecaster.weights[2] * 1000.0).round() / 1000.0,
            "system_drawdown": (forecaster.weights[3] * 1000.0).round() / 1000.0,
        },
        "hedge_updates": forecaster.updates,
        "lin_errs": lin_errs,
        "ml_errs": ml_errs,
    }))
}

pub fn forecast_bench(dirs: &[String], as_json: bool) -> bool {
    let mut rows = Vec::new();
    let mut all_lin: Vec<f64> = Vec::new();
    let mut all_ml: Vec<f64> = Vec::new();
    let mut ok = true;
    for d in dirs {
        match eval_session(Path::new(d)) {
            Ok(mut row) => {
                if let Some(a) = row["lin_errs"].as_array() {
                    all_lin.extend(a.iter().filter_map(Value::as_f64));
                }
                if let Some(a) = row["ml_errs"].as_array() {
                    all_ml.extend(a.iter().filter_map(Value::as_f64));
                }
                row.as_object_mut().map(|m| {
                    m.remove("lin_errs");
                    m.remove("ml_errs");
                });
                rows.push(row);
            }
            Err(e) => {
                eprintln!("forecast-bench: {e}");
                ok = false;
            }
        }
    }
    let agg_lin = summarize_errors(&all_lin);
    let agg_ml = summarize_errors(&all_ml);
    let agg_red = if agg_lin.mae_mib > 1e-6 {
        100.0 * (agg_lin.mae_mib - agg_ml.mae_mib) / agg_lin.mae_mib
    } else {
        0.0
    };
    let summary = json!({
        "sessions": rows,
        "aggregate": {
            "windows": agg_lin.count,
            "linear": {"mae_mib": (agg_lin.mae_mib * 10.0).round() / 10.0, "rmse_mib": (agg_lin.rmse_mib * 10.0).round() / 10.0, "bias_mib": (agg_lin.mean_bias_mib * 10.0).round() / 10.0, "optimistic_pct": (agg_lin.optimistic_pct * 10.0).round() / 10.0, "pessimistic_pct": (agg_lin.pessimistic_pct * 10.0).round() / 10.0},
            "ml": {"mae_mib": (agg_ml.mae_mib * 10.0).round() / 10.0, "rmse_mib": (agg_ml.rmse_mib * 10.0).round() / 10.0, "bias_mib": (agg_ml.mean_bias_mib * 10.0).round() / 10.0, "optimistic_pct": (agg_ml.optimistic_pct * 10.0).round() / 10.0, "pessimistic_pct": (agg_ml.pessimistic_pct * 10.0).round() / 10.0},
            "mae_reduction_pct": (agg_red * 10.0).round() / 10.0,
        }
    });
    if as_json {
        println!("{}", serde_json::to_string_pretty(&summary).unwrap_or_default());
    } else {
        println!("| Session | Windows | Linear MAE (MiB) | ML MAE (MiB) | MAE Reduction | Linear Bias | ML Bias | Linear RMSE | ML RMSE |");
        println!("|---|---:|---:|---:|---:|---:|---:|---:|---:|");
        for r in &rows {
            println!(
                "| {} | {} | {:.1} | {:.1} | {:+.1}% | {:+.1} | {:+.1} | {:.1} | {:.1} |",
                r["session"].as_str().unwrap_or("?"),
                r["windows"].as_u64().unwrap_or(0),
                r["linear"]["mae_mib"].as_f64().unwrap_or(0.0),
                r["ml"]["mae_mib"].as_f64().unwrap_or(0.0),
                r["mae_reduction_pct"].as_f64().unwrap_or(0.0),
                r["linear"]["bias_mib"].as_f64().unwrap_or(0.0),
                r["ml"]["bias_mib"].as_f64().unwrap_or(0.0),
                r["linear"]["rmse_mib"].as_f64().unwrap_or(0.0),
                r["ml"]["rmse_mib"].as_f64().unwrap_or(0.0),
            );
        }
        println!(
            "| **TOTAL** | **{}** | **{:.1}** | **{:.1}** | **{:+.1}%** | **{:+.1}** | **{:+.1}** | **{:.1}** | **{:.1}** |",
            agg_lin.count, agg_lin.mae_mib, agg_ml.mae_mib, agg_red, agg_lin.mean_bias_mib, agg_ml.mean_bias_mib, agg_lin.rmse_mib, agg_ml.rmse_mib
        );
    }
    ok && agg_lin.count > 0
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::optimizer::tests::{flat, obs, proc_};

    fn ramp(start_mib: f64, rate_mib_s: f64) -> Vec<(f64, f64)> {
        (0..20).map(|i| (i as f64 * 0.5, start_mib + rate_mib_s * (i as f64 * 0.5))).collect()
    }

    #[test]
    fn hedge_shifts_weight_away_from_overshooting_linear_expert() {
        let mut f = MlForecaster::new();
        let cfg = Settings::default();
        for sec in 0..25u64 {
            let mut o = obs(500.0, 900, 750, vec![proc_(2, "browser", Class::Background, ramp(100.0, 15.0))]);
            o.t_ns = sec * 1_000_000_000;
            o.free = (500.0 * MIB) as u64;
            let ms = optimizer::models(&o);
            let _ = f.step(&o, &ms, &cfg);
        }
        assert!(f.updates >= 10, "expected causal Hedge updates, got {}", f.updates);
        assert!(
            f.weights[1] > f.weights[0],
            "damped_profile ({:.3}) should outweigh linear_ramp ({:.3}) when free RAM stays flat",
            f.weights[1],
            f.weights[0]
        );
    }

    #[test]
    fn system_drawdown_detects_unmodeled_shm_drain() {
        let mut f = MlForecaster::new();
        let cfg = Settings::default();
        let mut last_drop = 0.0;
        for sec in 0..15u64 {
            let mut o = obs(500.0 - 20.0 * sec as f64, 900, 750, vec![proc_(1, "cluster", Class::Critical, flat(16.0))]);
            o.t_ns = sec * 1_000_000_000;
            let ms = optimizer::models(&o);
            let (_comb, drops) = f.step(&o, &ms, &cfg);
            last_drop = *drops.last().unwrap_or(&0.0);
        }
        assert!(last_drop > 30.0 * MIB, "expected unmodeled SHM drawdown > 30 MiB, got {:.1} MiB", last_drop / MIB);
    }

    #[test]
    fn profile_bank_records_oscillation_drops_and_peaks() {
        let mut bank = ProfileBank::default();
        let m1 = Model { pid: 7, name: "map-tiles".into(), class: Class::Normal, current: 200.0 * MIB, slope: 10.0 * MIB, peak: 200.0 * MIB, cap: 0.0, cap_reason: "none".into(), freezable: false };
        let m2 = Model { current: 50.0 * MIB, slope: 0.0, ..m1.clone() };
        bank.update(1.0, &[m1]);
        bank.update(2.0, &[m2]);
        let p = bank.get("map-tiles").unwrap();
        assert_eq!(p.drops, 1);
        assert!((p.seen_peak - 200.0 * MIB).abs() < 1.0);
    }

    #[test]
    fn ml_propose_returns_valid_plan_and_explanation() {
        let mut f = MlForecaster::new();
        let o = obs(400.0, 900, 750, vec![
            proc_(1, "cluster", Class::Critical, flat(16.0)),
            proc_(2, "media-indexer", Class::Background, ramp(60.0, 20.0)),
        ]);
        let ms = optimizer::models(&o);
        let cfg = Settings::default();
        let (plan, _cur, _best, expl) = f.propose(&o, &ms, &cfg);
        assert!(advisor::validate(&o, &ms, &plan).is_ok());
        assert!(expl.contains("Adaptive ML"));
    }
}
