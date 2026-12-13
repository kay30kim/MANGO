#include "ml_advisor.hpp"
#include "report.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

#include "advisor.hpp"
#include "session.hpp"

namespace mg {

const char *const EXPERT_NAMES[4] = {"linear_ramp", "damped_profile", "fast_velocity", "system_drawdown"};
static constexpr double MIN_WEIGHT = 0.03;
static constexpr double HEDGE_ETA = 2.0;
static constexpr double EVAL_HORIZON_S = 8.0;

void ProfileBank::update(double t_s, const std::vector<Model> &ms) {
    for (auto &m : ms) {
        if (m.cls == Class::Unmanaged) continue;
        ProgramProfile &entry = profiles[m.name];
        entry.observations++;
        auto it = pid_peak_.find(m.pid);
        if (it == pid_peak_.end()) it = pid_peak_.emplace(m.pid, m.current).first;
        double &p_peak = it->second;
        if (m.current > p_peak) p_peak = m.current;
        if (m.peak > p_peak) p_peak = m.peak;
        if (p_peak > entry.seen_peak) entry.seen_peak = p_peak;
        auto &hist = pid_hist_[m.pid];
        if (!hist.empty() && hist.back().second - m.current > 16.0 * MIB) {
            entry.drops++;
            entry.sustained_ticks = 0;
        }
        hist.push_back({t_s, m.current});
        while (!hist.empty() && (t_s - hist.front().first > 12.0 || hist.size() > 24)) hist.pop_front();
        if (m.slope > MIB) {
            if (entry.sustained_ticks < UINT32_MAX) entry.sustained_ticks++;
        } else if (entry.sustained_ticks > 0) entry.sustained_ticks--;
    }
}

double ProfileBank::fast_slope(int64_t pid, double now_s) const {
    auto it = pid_hist_.find(pid);
    if (it == pid_hist_.end()) return 0.0;
    const auto &hist = it->second;
    if (hist.size() < 3) return 0.0;
    double t2 = hist.back().first, v2 = hist.back().second;
    double target_t = now_s - 4.5;
    size_t start = 0;
    for (size_t i = 0; i < hist.size(); i++)
        if (hist[i].first >= target_t) { start = i; break; }
    if (hist.size() - start < 3) return 0.0;
    double t0 = hist[start].first, v0 = hist[start].second;
    double v1 = hist[start + (hist.size() - 1 - start) / 2].second;
    double dt = t2 - t0;
    if (dt < 1.5 || v1 <= v0 + 0.5 * MIB || v2 <= v1 + 0.5 * MIB) return 0.0;
    return std::max((v2 - v0) / dt, 0.0);
}

const ProgramProfile *ProfileBank::get(const std::string &name) const {
    auto it = profiles.find(name);
    return it == profiles.end() ? nullptr : &it->second;
}

double MlForecaster::t_sec(uint64_t t_ns) {
    if (!t0_ns_) t0_ns_ = t_ns;
    return (double)(t_ns > *t0_ns_ ? t_ns - *t0_ns_ : 0) / 1e9;
}

// Causal system-wide growth of unmodeled memory (/dev/shmem, kernel, launch bursts) in bytes/s
// over the last 4..6 s: the part of the free-RAM drop not explained by managed private growth.
double MlForecaster::unmodeled_drop_bps(double now_s) const {
    if (free_hist_.size() < 2) return 0.0;
    auto [t1, f1, m1] = free_hist_.back();
    auto first = free_hist_.front();
    for (auto &e : free_hist_)
        if (std::get<0>(e) >= now_s - 5.0) { first = e; break; }
    auto [t0, f0, m0] = first;
    double dt = t1 - t0;
    if (dt < 0.8) return 0.0;
    return std::max(std::max(f0 - f1, 0.0) - std::max(m1 - m0, 0.0), 0.0) / dt;
}

double MlForecaster::total_free_drop_bps(double now_s) const {
    if (free_hist_.size() < 2) return 0.0;
    auto [t1, f1, m1] = free_hist_.back();
    (void)m1;
    auto first = free_hist_.front();
    for (auto &e : free_hist_)
        if (std::get<0>(e) >= now_s - 5.0) { first = e; break; }
    double t0 = std::get<0>(first), f0 = std::get<1>(first);
    double dt = t1 - t0;
    if (dt < 0.8) return 0.0;
    return std::max((f0 - f1) / dt, 0.0);
}

double MlForecaster::observe_free(uint64_t t_ns, uint64_t total, uint64_t free, double managed_sum) {
    double t_s = t_sec(t_ns);
    double free_f = (double)free;
    free_hist_.push_back({t_s, free_f, managed_sum});
    while (!free_hist_.empty() && (t_s - std::get<0>(free_hist_.front()) > 12.0 || free_hist_.size() > 24)) free_hist_.pop_front();
    for (auto &p : pending_)
        if (t_s > p.t_s && t_s <= p.eval_end_s) p.realized_min_free = std::min(p.realized_min_free, free_f);
    double scale = std::max(0.08 * (double)total, 48.0 * MIB);
    while (!pending_.empty() && t_s >= pending_.front().eval_end_s) {
        PendingEval done = pending_.front();
        pending_.pop_front();
        double actual = done.realized_min_free;
        updates++;
        online_abs_err_linear += std::fabs(done.pred_min_free[0] - actual);
        online_abs_err_ml += std::fabs(done.ensemble_pred - actual);
        // signed residual: positive = we were optimistic (actual free was lower)
        double res = std::clamp(done.ensemble_pred - actual, -0.35 * (double)total, 0.35 * (double)total);
        residual_ema_bytes = 0.70 * residual_ema_bytes + 0.30 * res;
        for (size_t e = 0; e < 4; e++) {
            double err = done.pred_min_free[e] - actual;
            double asym = err > 0.0 ? 1.25 : 1.0;
            double loss = std::min(std::fabs(err) / scale * asym, 4.0);
            weights[e] *= std::exp(-HEDGE_ETA * loss);
        }
        renormalize();
    }
    return t_s;
}

void MlForecaster::renormalize() {
    double sum = weights[0] + weights[1] + weights[2] + weights[3];
    if (sum <= 0.0 || !std::isfinite(sum)) {
        weights = {0.30, 0.20, 0.25, 0.25};
        return;
    }
    for (auto &w : weights) w = std::max(w / sum, MIN_WEIGHT);
    double sum2 = weights[0] + weights[1] + weights[2] + weights[3];
    for (auto &w : weights) w /= sum2;
}

void MlForecaster::expert_forecasts(double now_s, const Observation &obs, const std::vector<Model> &ms, uint32_t horizon_s,
                                    std::array<Trajectories, 4> &trajs, std::array<std::vector<double>, 4> &extra_drop) const {
    size_t h = std::max<uint32_t>(horizon_s, 1);
    for (auto &t : trajs) t.clear();
    for (auto &d : extra_drop) d.assign(h, 0.0);
    double unmodeled_bps = unmodeled_drop_bps(now_s);
    double total_drop_bps = total_free_drop_bps(now_s);
    double free_f = (double)obs.free;
    for (auto &m : ms) {
        const ProgramProfile *prof = bank.get(m.name);
        double fslope = bank.fast_slope(m.pid, now_s);
        std::vector<double> e0, e1, e2, e3;
        for (size_t step = 1; step <= h; step++) {
            double t = (double)step;
            // 0: baseline linear ramp + spiky peak floor
            e0.push_back(m.want(t));
            // 1: damped, profile-aware curve (no linear overshoot on bounded or periodic bursts)
            double damped;
            if (prof && prof->drops > 0) {
                double target = std::max(0.90 * std::max(prof->seen_peak, m.peak), m.current);
                damped = m.current + (target - m.current) * (1.0 - std::exp(-t / 8.0));
            } else if (prof && prof->sustained_ticks >= 4) {
                damped = m.want(t);
            } else {
                damped = m.current + m.slope * 10.0 * (1.0 - std::exp(-t / 10.0));
            }
            e1.push_back(damped);
            // 2: fast short-window sustained velocity (catches new ramps before the 10 s gate)
            double eff_slope = std::max(m.slope, fslope);
            double fast;
            if (m.slope > MIB) fast = m.want(t);
            else {
                double proj = m.current + std::min(eff_slope * 10.0 * (1.0 - std::exp(-t / 10.0)), 0.35 * free_f);
                fast = m.peak - m.current > 32.0 * MIB ? std::max(proj, m.peak) : proj;
            }
            e2.push_back(fast);
            // 3: fast velocity + profile burst recall (paired with the unmodeled drawdown below)
            double sig = prof && prof->seen_peak > m.current + 16.0 * MIB && eff_slope > 0.5 * MIB ? std::max(fast, prof->seen_peak) : fast;
            e3.push_back(sig);
        }
        trajs[0].push_back(std::move(e0));
        trajs[1].push_back(std::move(e1));
        trajs[2].push_back(std::move(e2));
        trajs[3].push_back(std::move(e3));
    }
    // Expert 3 also takes the unmodeled free-RAM drawdown (/dev/shmem, startup waves) with a
    // saturating 22 s horizon.
    double modeled_fast_bps = 0.0;
    for (auto &m : ms) modeled_fast_bps += std::max(m.slope, bank.fast_slope(m.pid, now_s));
    double residual_drop_bps = std::max(total_drop_bps - modeled_fast_bps, unmodeled_bps);
    for (size_t step = 1; step <= h; step++) {
        double t = (double)step;
        extra_drop[3][step - 1] = std::min(residual_drop_bps * 22.0 * (1.0 - std::exp(-t / 22.0)), 0.85 * free_f);
    }
}

void MlForecaster::combine(const std::array<Trajectories, 4> &trajs, const std::array<std::vector<double>, 4> &extra_drop, size_t n_models,
                           uint32_t horizon_s, Trajectories &combined, std::vector<double> &combined_drop) const {
    size_t h = std::max<uint32_t>(horizon_s, 1);
    combined.assign(n_models, std::vector<double>(h, 0.0));
    combined_drop.assign(h, 0.0);
    for (size_t i = 0; i < n_models; i++)
        for (size_t s = 0; s < h; s++)
            combined[i][s] = weights[0] * trajs[0][i][s] + weights[1] * trajs[1][i][s] + weights[2] * trajs[2][i][s] + weights[3] * trajs[3][i][s];
    // A causal correction when the ensemble has been optimistic (only above 16 MiB, so quiet and
    // exact workloads stay untouched).
    double bias_guard = std::max(residual_ema_bytes - 16.0 * MIB, 0.0);
    for (size_t s = 0; s < h; s++) {
        double frac = std::min((double)(s + 1) / std::max(EVAL_HORIZON_S, 1.0), 1.5);
        combined_drop[s] = weights[0] * extra_drop[0][s] + weights[1] * extra_drop[1][s] + weights[2] * extra_drop[2][s] +
                           weights[3] * extra_drop[3][s] + 0.25 * bias_guard * frac;
    }
}

SimResult MlForecaster::simulate_with_drop(const Observation &obs, const std::vector<Model> &ms, const Trajectories &wants,
                                           const std::vector<double> &extra_drop, const Plan &plan, const Settings &cfg, const Plan &current) {
    SimResult sim = simulate_trajectories(obs, ms, wants, plan, cfg, current);
    double max_drop = 0.0;
    for (double d : extra_drop) max_drop = std::max(max_drop, d);
    if (max_drop > 0.0) {
        sim.min_free = std::max(sim.min_free - max_drop, 0.0);
        double extra_shortfall = 0.0;
        for (double d : extra_drop) extra_shortfall += std::max(std::min(cfg.reserve_bytes - std::max(sim.min_free, 0.0), d) / MIB, 0.0);
        sim.cost += W_RESERVE * extra_shortfall;
    }
    return sim;
}

static std::vector<double> head(const std::vector<double> &v, size_t n) { return std::vector<double>(v.begin(), v.begin() + (long)std::min(n, v.size())); }

void MlForecaster::step(const Observation &obs, const std::vector<Model> &ms, const Settings &cfg, Trajectories &combined, std::vector<double> &combined_drop) {
    double managed_sum = 0.0;
    for (auto &m : ms) managed_sum += m.current;
    double t_s = observe_free(obs.t_ns, obs.total, obs.free, managed_sum);
    bank.update(t_s, ms);
    std::array<Trajectories, 4> trajs;
    std::array<std::vector<double>, 4> drops;
    expert_forecasts(t_s, obs, ms, cfg.horizon_s, trajs, drops);
    combine(trajs, drops, ms.size(), cfg.horizon_s, combined, combined_drop);
    Settings short_cfg{(uint32_t)EVAL_HORIZON_S, cfg.reserve_bytes};
    Plan current = Plan::keep(obs.tier_normal, obs.tier_background);
    std::array<double, 4> pred_short{};
    for (size_t e = 0; e < 4; e++)
        pred_short[e] = simulate_with_drop(obs, ms, trajs[e], head(drops[e], (size_t)EVAL_HORIZON_S), current, short_cfg, current).min_free;
    double ensemble_short = simulate_with_drop(obs, ms, combined, head(combined_drop, (size_t)EVAL_HORIZON_S), current, short_cfg, current).min_free;
    pending_.push_back(PendingEval{t_s, t_s + EVAL_HORIZON_S, pred_short, ensemble_short, (double)obs.free});
    while (pending_.size() > 256) pending_.pop_front();
}

std::pair<const char *, double> MlForecaster::dominant_expert() const {
    size_t best = 0;
    for (size_t i = 1; i < 4; i++)
        if (weights[i] > weights[best]) best = i;
    return {EXPERT_NAMES[best], weights[best]};
}

std::tuple<Plan, SimResult, SimResult, std::string> MlForecaster::propose(const Observation &obs, const std::vector<Model> &ms, const Settings &cfg) {
    Trajectories combined;
    std::vector<double> combined_drop;
    step(obs, ms, cfg, combined, combined_drop);
    Plan current = Plan::keep(obs.tier_normal, obs.tier_background);
    // simulate_with_drop() already charges combined_drop against the reserve (no double counting)
    SimResult cur_res = simulate_with_drop(obs, ms, combined, combined_drop, current, cfg, current);
    Plan best = current;
    SimResult best_res = cur_res;
    auto grid_of = [](Bounds b, uint32_t step, uint32_t cur) {
        std::vector<uint32_t> v{cur};
        for (uint32_t x = b.first; x <= b.second; x += step)
            if (std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x);
        if (std::find(v.begin(), v.end(), b.second) == v.end()) v.push_back(b.second);
        return v;
    };
    auto n_grid = grid_of(obs.bounds_normal, 25, obs.tier_normal);
    auto b_grid = grid_of(obs.bounds_background, 25, obs.tier_background);
    auto growth = [&](size_t i) { return (combined[i].empty() ? ms[i].current : combined[i].back()) - ms[i].current; };
    std::vector<size_t> freezable;
    for (size_t i = 0; i < ms.size(); i++) {
        const Model &m = ms[i];
        if (m.cappable() && m.cls == Class::Background && m.cap == 0.0 && (m.freezable || growth(i) > 15.0 * MIB)) freezable.push_back(i);
    }
    std::stable_sort(freezable.begin(), freezable.end(), [&](size_t a, size_t b) { return growth(b) < growth(a); });
    if (freezable.size() > 3) freezable.resize(3);
    std::vector<std::pair<int64_t, uint64_t>> release;
    for (auto &m : ms)
        if (m.cap > 0.0 && m.cap_reason == "remote" && !m.pinned()) release.push_back({m.pid, 0});
    auto try_plan = [&](const Plan &p) {
        if (!validate(obs, ms, p)) return;
        SimResult r = simulate_with_drop(obs, ms, combined, combined_drop, p, cfg, current);
        if (r.cost + 1e-6 < best_res.cost) {
            best = p;
            best_res = r;
        }
    };
    for (uint32_t tn : n_grid)
        for (uint32_t tb : b_grid) {
            for (size_t mask = 0; mask < ((size_t)1 << freezable.size()); mask++) {
                Plan p{tn, tb, {}};
                for (size_t bit = 0; bit < freezable.size(); bit++)
                    if (mask & ((size_t)1 << bit)) {
                        const Model &m = ms[freezable[bit]];
                        p.caps.push_back({m.pid, (uint64_t)std::max(m.current + 2.0 * MIB, 4.0 * MIB)});
                    }
                try_plan(p);
            }
            if (!release.empty()) try_plan(Plan{tn, tb, release});
        }
    auto [top_name, top_w] = dominant_expert();
    std::string mae_note = updates > 0 ? sfmt("; online 8s MAE %.1f vs linear %.1f MiB (%u updates)", online_abs_err_ml / updates / MIB,
                                              online_abs_err_linear / updates / MIB, updates)
                                       : "; warming up online Hedge weights";
    std::string explanation = sfmt("Adaptive ML (Hedge top=%s %.0f%%, %zu profiles%s): predicted min_free %.0f MiB (current %.0f MiB)", top_name,
                                   top_w * 100.0, bank.profiles.size(), mae_note.c_str(), best_res.min_free / MIB, cur_res.min_free / MIB);
    return {best, cur_res, best_res, explanation};
}

int run_ml() {
    bool hang = false;
    MlForecaster f;
    std::string line;
    while (std::getline(std::cin, line)) {
        auto v = Value::parse(line);
        if (!v) continue;
        if ((*v)["type"] == "fault") hang = (*v)["kind"] == "hang";
        else if ((*v)["type"] == "observation" && !hang) {
            Observation obs = observation_from_message(*v);
            std::vector<Model> ms;
            for (auto &m : (*v)["models"].items())
                if (auto x = Model::from_json(m)) ms.push_back(*x);
            Settings cfg{(uint32_t)(*v)["horizon_s"].u64_or(30), (*v)["reserve"].f64_or(128.0 * MIB)};
            auto [plan, cur, best, explanation] = f.propose(obs, ms, cfg);
            std::cout << obj({{"type", "plan"}, {"plan", plan.to_json()}, {"explanation", explanation}}).dump() << "\n" << std::flush;
        }
    }
    return 0;
}

namespace {

struct ForecastStats {
    size_t count = 0;
    double mae_mib = 0, rmse_mib = 0, mean_bias_mib = 0, optimistic_pct = 0, pessimistic_pct = 0;
};

ForecastStats summarize_errors(const std::vector<double> &errs) {
    ForecastStats s;
    if (errs.empty()) return s;
    double n = (double)errs.size(), sum_abs = 0, sum_sq = 0, sum_signed = 0;
    size_t opt = 0, pess = 0;
    for (double e : errs) {
        double m = e / MIB;
        sum_abs += std::fabs(m);
        sum_sq += m * m;
        sum_signed += m;
        if (m > 1.0) opt++;
        else if (m < -1.0) pess++;
    }
    s.count = errs.size();
    s.mae_mib = sum_abs / n;
    s.rmse_mib = std::sqrt(sum_sq / n);
    s.mean_bias_mib = sum_signed / n;
    s.optimistic_pct = 100.0 * (double)opt / n;
    s.pessimistic_pct = 100.0 * (double)pess / n;
    return s;
}

double r1(double x) { return std::round(x * 10.0) / 10.0; }

Value stats_json(const ForecastStats &s) {
    return obj({{"mae_mib", r1(s.mae_mib)}, {"rmse_mib", r1(s.rmse_mib)}, {"bias_mib", r1(s.mean_bias_mib)},
                {"optimistic_pct", r1(s.optimistic_pct)}, {"pessimistic_pct", r1(s.pessimistic_pct)}});
}

double reduction(const ForecastStats &lin, const ForecastStats &ml) {
    return lin.mae_mib > 1e-6 ? 100.0 * (lin.mae_mib - ml.mae_mib) / lin.mae_mib : 0.0;
}

} // namespace

Result<Value> eval_session(const std::string &dir) {
    std::vector<std::string> lines;
    std::string err;
    if (!read_stream(dir, lines, &err)) return Result<Value>::err(dir + ": " + err);
    std::vector<Value> recs;
    for (auto &l : lines)
        if (auto v = Value::parse(l)) recs.push_back(std::move(*v));
    const Value *start = nullptr;
    for (auto &r : recs)
        if (r["type"] == "event" && r["kind"] == "start") { start = &r; break; }
    std::vector<const Value *> samples;
    for (auto &r : recs)
        if (r["type"] == "sample") samples.push_back(&r);
    if (samples.size() < 10) return Result<Value>::err(sfmt("%s: too few samples (%zu)", dir.c_str(), samples.size()));
    uint64_t t_last = (*samples.back())["t_ns"].u64_or(0);
    const uint32_t horizon_s = 30;
    const uint64_t horizon_ns = (uint64_t)horizon_s * 1000000000ull;
    MlForecaster f;
    std::vector<double> lin_errs, ml_errs;
    uint64_t last_eval_t = 0;
    for (size_t idx = 5; idx < samples.size(); idx++) {
        uint64_t t = (*samples[idx])["t_ns"].u64_or(0);
        if (last_eval_t > 0 && (t > last_eval_t ? t - last_eval_t : 0) < 950000000ull) continue;
        last_eval_t = t;
        std::vector<const Value *> upto(samples.begin(), samples.begin() + (long)idx + 1);
        auto obs = observe(upto, start, 60.0);
        if (!obs) continue;
        auto ms = models(*obs);
        Settings cfg{horizon_s, obs->reserve(128.0 * MIB)};
        Trajectories combined;
        std::vector<double> combined_drop;
        f.step(*obs, ms, cfg, combined, combined_drop);
        if (t == 0 || t + horizon_ns > t_last) continue;
        std::optional<uint64_t> actual;
        for (size_t j = idx + 1; j < samples.size(); j++) {
            if ((*samples[j])["t_ns"].u64_or(0) > t + horizon_ns) break;
            if (auto fr = (*samples[j])["free"].as_u64()) actual = actual ? std::min(*actual, *fr) : *fr;
        }
        if (!actual) continue;
        Plan current = Plan::keep(obs->tier_normal, obs->tier_background);
        double lin_pred = simulate(*obs, ms, current, cfg, current).min_free;
        double ml_pred = MlForecaster::simulate_with_drop(*obs, ms, combined, combined_drop, current, cfg, current).min_free;
        lin_errs.push_back(lin_pred - (double)*actual);
        ml_errs.push_back(ml_pred - (double)*actual);
    }
    ForecastStats lin = summarize_errors(lin_errs), ml = summarize_errors(ml_errs);
    std::string label = base_name(dir);  // as Rust Path::file_name: a trailing separator is ignored
    if (label.empty()) label = "session";
    Array le, me;
    for (double e : lin_errs) le.push_back(e);
    for (double e : ml_errs) me.push_back(e);
    return obj({{"session", label}, {"windows", (unsigned long long)lin.count}, {"linear", stats_json(lin)}, {"ml", stats_json(ml)},
                {"mae_reduction_pct", r1(reduction(lin, ml))},
                {"final_weights", obj({{"linear_ramp", std::round(f.weights[0] * 1000.0) / 1000.0}, {"damped_profile", std::round(f.weights[1] * 1000.0) / 1000.0},
                                       {"fast_velocity", std::round(f.weights[2] * 1000.0) / 1000.0}, {"system_drawdown", std::round(f.weights[3] * 1000.0) / 1000.0}})},
                {"hedge_updates", f.updates}, {"lin_errs", Value(le)}, {"ml_errs", Value(me)}});
}

bool forecast_bench(const std::vector<std::string> &dirs, bool as_json) {
    Array rows;
    std::vector<double> all_lin, all_ml;
    bool ok = true;
    for (auto &d : dirs) {
        auto row = eval_session(d);
        if (!row) {
            std::cerr << "forecast-bench: " << row.error() << "\n";
            ok = false;
            continue;
        }
        for (auto &e : row.value()["lin_errs"].items())
            if (auto x = e.as_f64()) all_lin.push_back(*x);
        for (auto &e : row.value()["ml_errs"].items())
            if (auto x = e.as_f64()) all_ml.push_back(*x);
        row.value().erase("lin_errs");
        row.value().erase("ml_errs");
        rows.push_back(row.value());
    }
    ForecastStats lin = summarize_errors(all_lin), ml = summarize_errors(all_ml);
    double red = reduction(lin, ml);
    if (as_json) {
        Value summary = obj({{"sessions", Value(rows)},
                             {"aggregate", obj({{"windows", (unsigned long long)lin.count}, {"linear", stats_json(lin)}, {"ml", stats_json(ml)},
                                                {"mae_reduction_pct", r1(red)}})}});
        std::cout << summary.pretty() << "\n";
    } else {
        std::cout << "| Session | Windows | Linear MAE (MiB) | ML MAE (MiB) | MAE Reduction | Linear Bias | ML Bias | Linear RMSE | ML RMSE |\n";
        std::cout << "|---|---:|---:|---:|---:|---:|---:|---:|---:|\n";
        for (auto &r : rows)
            std::cout << sfmt("| %s | %llu | %.1f | %.1f | %+.1f%% | %+.1f | %+.1f | %.1f | %.1f |\n", r["session"].str_or("?").c_str(),
                              (unsigned long long)r["windows"].u64_or(0), r["linear"]["mae_mib"].f64_or(0), r["ml"]["mae_mib"].f64_or(0),
                              r["mae_reduction_pct"].f64_or(0), r["linear"]["bias_mib"].f64_or(0), r["ml"]["bias_mib"].f64_or(0),
                              r["linear"]["rmse_mib"].f64_or(0), r["ml"]["rmse_mib"].f64_or(0));
        std::cout << sfmt("| **TOTAL** | **%zu** | **%.1f** | **%.1f** | **%+.1f%%** | **%+.1f** | **%+.1f** | **%.1f** | **%.1f** |\n", lin.count,
                          lin.mae_mib, ml.mae_mib, red, lin.mean_bias_mib, ml.mean_bias_mib, lin.rmse_mib, ml.rmse_mib);
    }
    return ok && lin.count > 0;
}

} // namespace mg
