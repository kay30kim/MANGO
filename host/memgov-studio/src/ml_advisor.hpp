// Adaptive ML advisor: strictly causal online Hedge ensemble + per-program signatures +
// system-wide free-RAM drawdown tracker.
//
// Runs 100% locally with no cloud or external ML dependency (`memgov-studio advisor-ml`) and plugs
// into the top rung of the fallback ladder (advisor.cpp).
//
// Why it exists:
//   The baseline simulator (optimizer.cpp) extrapolates every growing process linearly for 30 s
//   (`current + slope * t`) with a strict 10 s three-thirds slope gate, and assumes non-private
//   memory (`other = used - managed`: /dev/shmem, kernel, new workloads) stays constant. On real QNX
//   sessions that gives two error modes:
//     1. optimistic under-prediction when /dev/shmem or new ramps drain free RAM faster than the
//        10 s private-memory slope gate detects (cockpit, ota-under-load, shm-gap);
//     2. pessimistic overshoot when bounded caches or periodic bursts are extrapolated linearly for
//        30 s (bursty-apps, fallback-drill, slow-growth).
//
// How it works (strictly causal, no future leakage):
//   1. ProfileBank tracks per-executable-name signatures (seen peak, drops, sustained leak streaks)
//      and short-horizon (4 s) per-PID velocity.
//   2. The forecaster tracks causal system-wide free-RAM drawdown (4-6 s) and separates unmodeled
//      drawdown (/dev/shmem, launch bursts) from already-modeled private growth.
//   3. Four causal experts forecast min_free and per-process demand over 1..H:
//        linear_ramp      baseline Model::want(t) (zero-degradation anchor for steady leaks)
//        damped_profile   saturating exponential ramp + ProfileBank bounded-wave envelope
//        fast_velocity    short-window (4 s) per-process velocity (catches ramp onset early)
//        system_drawdown  fast_velocity + causal unmodeled system/SHM free-RAM drawdown
//   4. An 8 s feedback queue evaluates realized min_free once each window elapses and updates the
//      expert weights by multiplicative Hedge (1.25x penalty on optimistic under-prediction, 3%
//      exploration floor) plus a bounded causal residual tracker.
#pragma once
#include <array>
#include <deque>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "optimizer.hpp"
#include "util.hpp"

namespace mg {

extern const char *const EXPERT_NAMES[4];

struct ProgramProfile {
    double seen_peak = 0;
    uint32_t drops = 0, sustained_ticks = 0, observations = 0;
};

struct ProfileBank {
    std::map<std::string, ProgramProfile> profiles;
    void update(double t_s, const std::vector<Model> &ms);
    // Causal short-window (2..5 s) sustained growth velocity of a pid, in bytes/s. Needs growth in
    // both halves of the window so a single-step cache fill does not explode.
    double fast_slope(int64_t pid, double now_s) const;
    const ProgramProfile *get(const std::string &name) const;

private:
    std::map<int64_t, double> pid_peak_;
    std::map<int64_t, std::deque<std::pair<double, double>>> pid_hist_;
};

using Trajectories = std::vector<std::vector<double>>;  // [model][step - 1]

class MlForecaster {
public:
    std::array<double, 4> weights{0.30, 0.20, 0.25, 0.25};
    ProfileBank bank;
    uint32_t updates = 0;
    double online_abs_err_linear = 0, online_abs_err_ml = 0;
    // Causal EWMA of the realized optimistic residual (predicted free - actual free) over 8 s.
    double residual_ema_bytes = 0;

    double observe_free(uint64_t t_ns, uint64_t total, uint64_t free, double managed_sum);
    void expert_forecasts(double now_s, const Observation &obs, const std::vector<Model> &ms, uint32_t horizon_s,
                          std::array<Trajectories, 4> &trajs, std::array<std::vector<double>, 4> &extra_drop) const;
    void combine(const std::array<Trajectories, 4> &trajs, const std::array<std::vector<double>, 4> &extra_drop, size_t n_models,
                 uint32_t horizon_s, Trajectories &combined, std::vector<double> &combined_drop) const;
    static SimResult simulate_with_drop(const Observation &obs, const std::vector<Model> &ms, const Trajectories &wants,
                                        const std::vector<double> &extra_drop, const Plan &plan, const Settings &cfg, const Plan &current);
    // Strictly causal step: realized feedback + profiles, then the combined trajectories and the
    // combined unmodeled drawdown.
    void step(const Observation &obs, const std::vector<Model> &ms, const Settings &cfg, Trajectories &combined, std::vector<double> &combined_drop);
    std::pair<const char *, double> dominant_expert() const;
    // A valid plan scored against the adaptive ensemble; returns (plan, current, best, explanation).
    std::tuple<Plan, SimResult, SimResult, std::string> propose(const Observation &obs, const std::vector<Model> &ms, const Settings &cfg);

private:
    struct PendingEval {
        double t_s, eval_end_s;
        std::array<double, 4> pred_min_free;
        double ensemble_pred, realized_min_free;
    };
    std::deque<std::tuple<double, double, double>> free_hist_;  // (t_s, free bytes, managed bytes)
    std::deque<PendingEval> pending_;
    std::optional<uint64_t> t0_ns_;
    double t_sec(uint64_t t_ns);
    double unmodeled_drop_bps(double now_s) const;
    double total_free_drop_bps(double now_s) const;
    void renormalize();
};

// `memgov-studio advisor-ml`: the NDJSON advisor protocol on stdin/stdout.
int run_ml();
// Causal 30 s min_free forecast benchmark of one recorded session directory.
Result<Value> eval_session(const std::string &dir);
// `memgov-studio forecast-bench`; false if a session failed or nothing was evaluated.
bool forecast_bench(const std::vector<std::string> &dirs, bool as_json);

} // namespace mg
