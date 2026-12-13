#include "solver.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>

#include "Highs.h"

namespace mg {

const char *const SOLVER_ENGINE = "HiGHS (MILP, branch and cut)";

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();

// A linear expression: sum of coefficient x variable, plus a constant.
struct Expr {
    std::vector<std::pair<int, double>> terms;
    double c = 0.0;
    Expr() = default;
    Expr(double k) : c(k) {}
    static Expr var(int v, double k = 1.0) {
        Expr e;
        e.terms.push_back({v, k});
        return e;
    }
    Expr &operator+=(const Expr &o) {
        terms.insert(terms.end(), o.terms.begin(), o.terms.end());
        c += o.c;
        return *this;
    }
    Expr &operator-=(const Expr &o) {
        for (auto &t : o.terms) terms.push_back({t.first, -t.second});
        c -= o.c;
        return *this;
    }
    Expr scaled(double k) const {
        Expr e = *this;
        for (auto &t : e.terms) t.second *= k;
        e.c *= k;
        return e;
    }
};
Expr operator+(Expr a, const Expr &b) { return a += b; }
Expr operator-(Expr a, const Expr &b) { return a -= b; }

struct Opt {
    uint64_t cap;
    bool current;
    std::vector<double> held;  // MiB held at each MILP time point under this budget
    double held_back;          // MiB*s held back by the budget over the horizon
};

// Budget options for one process. The first option is always "what it has now". `points` are the
// MILP time points; the held-back cost is integrated second by second over `h` seconds.
std::vector<Opt> options(const Model &m, size_t h, const std::vector<double> &points, const std::vector<double> &steps) {
    std::vector<double> want_s, want_p;
    for (size_t t = 1; t <= h; t++) want_s.push_back(m.want((double)t) / MIB);
    for (double t : points) want_p.push_back(m.want(t) / MIB);
    double max_want = 0.0;
    for (double w : want_s) max_want = std::max(max_want, w);
    double cur_mib = m.current / MIB;
    auto make = [&](uint64_t cap, bool current) {
        // On QNX, RLIMIT_DATA < current freezes growth but never reclaims held RAM.
        auto clip = [&](double w) { return cap > 0 ? std::max(std::min(w, (double)cap / MIB), std::min(cur_mib, w)) : w; };
        Opt o{cap, current, {}, 0.0};
        for (double w : want_p) o.held.push_back(clip(w));
        for (double w : want_s) o.held_back += std::max(w - clip(w), 0.0);
        return o;
    };
    std::vector<Opt> v{make((uint64_t)m.cap, true)};
    auto push = [&](uint64_t cap) {
        for (auto &o : v)
            if (std::fabs((double)o.cap - (double)cap) < 0.5 * MIB) return;
        v.push_back(make(cap, false));
    };
    if (m.cap > 0.0 && !m.pinned()) push(0);  // remove the cap a controller set, once the process is below it
    for (double s : steps) {
        double cap = m.current + s * MIB;
        if (cap / MIB < max_want - 0.25) push((uint64_t)cap);  // only budgets that actually bind within the horizon
    }
    return v;
}

// A linear expression with its value under the warm start and its bounds, tracked while the model
// is built (the bounds give tight big-M values, the warm values a complete initial solution).
struct Tracked {
    Expr e;
    double warm, lo, hi;
    static Tracked constant(double c) { return Tracked{Expr(c), c, c, c}; }
};
Tracked add(const Tracked &a, const Tracked &b) { return Tracked{a.e + b.e, a.warm + b.warm, a.lo + b.lo, a.hi + b.hi}; }
Tracked sub(const Tracked &a, const Tracked &b) { return Tracked{a.e - b.e, a.warm - b.warm, a.lo - b.hi, a.hi - b.lo}; }

struct Row {
    Expr e;  // lower <= e.terms <= upper, with the constant moved to the bounds
    double lower, upper;
};

struct Builder {
    std::vector<double> lo, hi;
    std::vector<bool> integer;
    std::vector<Row> cons;
    std::vector<std::pair<int, double>> initial;
    size_t binaries = 0;

    int var(double l, double h) {
        lo.push_back(l);
        hi.push_back(h);
        integer.push_back(false);
        return (int)lo.size() - 1;
    }
    int binary() {
        int v = var(0.0, 1.0);
        integer[(size_t)v] = true;
        return v;
    }
    void leq(const Expr &a, const Expr &b) { cons.push_back(Row{a - b, -INF, 0.0}); }  // a <= b
    void geq(const Expr &a, const Expr &b) { cons.push_back(Row{a - b, 0.0, INF}); }   // a >= b
    void eq(const Expr &a, double k) { cons.push_back(Row{a - Expr(k), 0.0, 0.0}); }

    // o = min(g, max(0, e)), which equals max(0, min(g, e)) because g >= 0. When the bounds already
    // decide it (never above the tier, nothing to refuse, or always far above it) no binary is needed.
    Tracked refused(const Tracked &g, const Tracked &e) {
        if (g.hi <= 0.0 || e.hi <= 0.0) return Tracked::constant(0.0);
        if (e.lo >= g.hi) return g;
        double big_m = std::max(std::max(g.hi, 0.0) + std::max(-e.lo, 0.0), std::max(e.hi, 0.0)) + 1.0;
        int mn = var(std::min(e.lo, 0.0) - 1.0, std::max(g.hi, 0.0) + 1.0);
        int o = var(0.0, std::max(g.hi, 0.0) + 1.0);
        int d = binary();
        int gm = binary();
        binaries += 2;
        Expr MN = Expr::var(mn), O = Expr::var(o);
        leq(MN, g.e);
        leq(MN, e.e);
        geq(MN, g.e - Expr::var(d, big_m));
        geq(MN, e.e - (Expr(big_m) - Expr::var(d, big_m)));
        geq(O, MN);
        leq(O, MN + (Expr(big_m) - Expr::var(gm, big_m)));
        leq(O, Expr::var(gm, big_m));
        double mn_v = std::min(g.warm, e.warm);
        double o_v = std::max(mn_v, 0.0);
        initial.push_back({mn, mn_v});
        initial.push_back({o, o_v});
        initial.push_back({d, g.warm <= e.warm ? 0.0 : 1.0});
        initial.push_back({gm, mn_v > 0.0 ? 1.0 : 0.0});
        return Tracked{O, o_v, 0.0, std::max(g.hi, 0.0)};
    }
};

struct Solved {
    std::vector<double> values;
    const char *status;
    double objective;
};

// Solves and returns the values of every variable, the status and the objective (constant included).
Result<Solved> run(const Builder &b, const Expr &objective, double limit_s, double gap) {
    Highs h;
    h.setOptionValue("output_flag", false);
    h.setOptionValue("mip_rel_gap", gap);
    h.setOptionValue("threads", 1);
    h.setOptionValue("time_limit", limit_s);
    const HighsInt n = (HighsInt)b.lo.size();
    std::vector<double> cost((size_t)n, 0.0);
    for (auto &t : objective.terms) cost[(size_t)t.first] += t.second;
    if (h.addVars(n, b.lo.data(), b.hi.data()) != HighsStatus::kOk) return Result<Solved>::err("MILP solver failed: cannot add variables");
    h.changeColsCost(0, n - 1, cost.data());
    std::vector<HighsVarType> integrality((size_t)n);
    for (HighsInt i = 0; i < n; i++) integrality[(size_t)i] = b.integer[(size_t)i] ? HighsVarType::kInteger : HighsVarType::kContinuous;
    h.changeColsIntegrality(0, n - 1, integrality.data());
    std::vector<double> rlo, rhi, val;
    std::vector<HighsInt> start, index;
    for (auto &r : b.cons) {
        std::map<int, double> merged;
        for (auto &t : r.e.terms) merged[t.first] += t.second;
        start.push_back((HighsInt)index.size());
        for (auto &kv : merged) {
            index.push_back(kv.first);
            val.push_back(kv.second);
        }
        rlo.push_back(r.lower == -INF ? -INF : r.lower - r.e.c);
        rhi.push_back(r.upper == INF ? INF : r.upper - r.e.c);
    }
    if (h.addRows((HighsInt)b.cons.size(), rlo.data(), rhi.data(), (HighsInt)index.size(), start.data(), index.data(), val.data()) != HighsStatus::kOk)
        return Result<Solved>::err("MILP solver failed: cannot add constraints");
    if (!b.initial.empty()) {
        HighsSolution init;
        init.col_value.assign((size_t)n, 0.0);
        for (auto &iv : b.initial) init.col_value[(size_t)iv.first] = iv.second;
        h.setSolution(init);
    }
    if (h.run() == HighsStatus::kError) return Result<Solved>::err("MILP solver failed: HiGHS error while solving the model");
    const char *status;
    switch (h.getModelStatus()) {
    case HighsModelStatus::kTimeLimit:
    case HighsModelStatus::kSolutionLimit:
    case HighsModelStatus::kInterrupt:
    case HighsModelStatus::kIterationLimit:
    case HighsModelStatus::kMemoryLimit: status = "time limit (best found)"; break;
    case HighsModelStatus::kOptimal:
    case HighsModelStatus::kObjectiveBound:
    case HighsModelStatus::kObjectiveTarget: {
        double g = h.getInfo().mip_gap;
        status = std::isfinite(g) && g > 0.0 ? "gap limit" : "optimal";
        break;
    }
    case HighsModelStatus::kInfeasible:
    case HighsModelStatus::kUnboundedOrInfeasible: return Result<Solved>::err("MILP solver failed: infeasible");
    case HighsModelStatus::kUnbounded: return Result<Solved>::err("MILP solver failed: unbounded");
    default: return Result<Solved>::err("MILP solver failed: " + h.modelStatusToString(h.getModelStatus()));
    }
    if (h.getInfo().primal_solution_status != kSolutionStatusFeasible) return Result<Solved>::err("MILP solver failed: NoSolutionFound");
    Solved s{h.getSolution().col_value, status, objective.c};
    for (auto &t : objective.terms) s.objective += t.second * s.values[(size_t)t.first];
    return s;
}

} // namespace

Result<Outcome> solve(const Observation &obs, const Settings &cfg, const SolverConfig &sc, const Plan *warm_in) {
    auto started = std::chrono::steady_clock::now();
    std::vector<Model> ms = models(obs);
    size_t h = cfg.horizon_s;
    // Time points: the middle second of each `step_s` block of seconds 1..H, standing for `width` s.
    size_t step = std::max<uint32_t>(sc.step_s, 1);
    std::vector<std::pair<double, double>> blocks;
    for (size_t k = 0; k < (h + step - 1) / step; k++) {
        size_t lo = k * step + 1, hi = std::min((k + 1) * step, h);
        blocks.push_back({(double)(lo + hi) / 2.0, (double)(hi - lo + 1)});
    }
    std::vector<double> points;
    for (auto &b : blocks) points.push_back(b.first);
    size_t np = points.size();
    double total = (double)obs.total / MIB;
    double used = (double)(obs.total - std::min(obs.free, obs.total)) / MIB;
    double managed = 0;
    for (auto &m : ms) managed += m.current / MIB;
    double other = std::max(used - managed, 0.0);
    double reserve = cfg.reserve_bytes / MIB;
    Plan current = Plan::keep(obs.tier_normal, obs.tier_background);
    Plan warm = warm_in ? *warm_in : current;

    Builder b;
    Expr objective(0.0);

    // Per-class held and growth for every t: [critical, normal, background].
    std::vector<std::array<Tracked, 3>> held(np, {Tracked::constant(0), Tracked::constant(0), Tracked::constant(0)});
    std::vector<std::array<Tracked, 3>> growth(np, {Tracked::constant(0), Tracked::constant(0), Tracked::constant(0)});
    struct Chosen { size_t model; std::vector<std::pair<int, Opt>> opts; };
    std::vector<Chosen> choice;
    for (size_t i = 0; i < ms.size(); i++) {
        const Model &m = ms[i];
        size_t k = std::min((size_t)m.cls, (size_t)2);
        double h0 = m.current / MIB;
        double w = class_weight(m.cls);
        if (m.cappable()) {
            std::vector<Opt> opts = options(m, h, points, sc.budget_steps_mib);
            // the warm-start option: the warm plan's cap for this pid, if it is one of the options
            size_t pick = 0;
            if (auto c = warm.cap_for(m.pid)) {
                for (size_t j = 0; j < opts.size(); j++)
                    if (std::fabs((double)opts[j].cap - (double)*c) < 0.5 * MIB) { pick = j; break; }
            }
            for (size_t t = 0; t < np; t++) {
                double hmin = INF, hmax = -std::numeric_limits<double>::max(), gmin = INF, gmax = -std::numeric_limits<double>::max();
                for (auto &o : opts) {
                    double x = o.held[t], g = std::max(x - h0, 0.0);
                    hmin = std::min(hmin, x);
                    hmax = std::max(hmax, x);
                    gmin = std::min(gmin, g);
                    gmax = std::max(gmax, g);
                }
                held[t][k].lo += hmin;
                held[t][k].hi += hmax;
                held[t][k].warm += opts[pick].held[t];
                growth[t][k].lo += gmin;
                growth[t][k].hi += gmax;
                growth[t][k].warm += std::max(opts[pick].held[t] - h0, 0.0);
            }
            Expr one(0.0);
            Chosen chosen{i, {}};
            for (size_t idx = 0; idx < opts.size(); idx++) {
                Opt &o = opts[idx];
                int y = b.binary();
                b.binaries++;
                b.initial.push_back({y, idx == pick ? 1.0 : 0.0});
                one += Expr::var(y);
                objective += Expr::var(y, W_BUDGET * w * o.held_back + (o.current ? 0.0 : W_CHANGE));
                for (size_t t = 0; t < np; t++) {
                    held[t][k].e += Expr::var(y, o.held[t]);
                    growth[t][k].e += Expr::var(y, std::max(o.held[t] - h0, 0.0));
                }
                chosen.opts.push_back({y, o});
            }
            b.eq(one, 1.0);
            choice.push_back(std::move(chosen));
        } else {
            double back = 0.0;
            for (size_t t = 1; t <= h; t++) back += std::max(m.want((double)t) / MIB - m.demand((double)t, m.cap) / MIB, 0.0);
            for (size_t t = 0; t < np; t++) {
                double d = m.demand(points[t], m.cap) / MIB;
                double g = std::max(d - h0, 0.0);
                std::pair<decltype(&held[t][k]), double> both[2] = {{&held[t][k], d}, {&growth[t][k], g}};
                for (auto &pr : both) {
                    pr.first->e += Expr(pr.second);
                    pr.first->warm += pr.second;
                    pr.first->lo += pr.second;
                    pr.first->hi += pr.second;
                }
            }
            objective += Expr(W_BUDGET * w * back);  // constant: memgov's own caps, kept by every plan
        }
    }

    // Tier choice per class, as MiB of system use allowed.
    std::vector<std::vector<std::pair<int, uint32_t>>> tier_vars;
    std::vector<Tracked> tier_mib;
    struct TierSpec { Bounds bounds; uint32_t cur, warm; };
    for (TierSpec ts : {TierSpec{obs.bounds_normal, obs.tier_normal, warm.tier_normal}, TierSpec{obs.bounds_background, obs.tier_background, warm.tier_background}}) {
        Expr one(0.0);
        Tracked level{Expr(0.0), 0.0, std::numeric_limits<double>::max(), -std::numeric_limits<double>::max()};
        std::vector<std::pair<int, uint32_t>> list;
        std::vector<uint32_t> taus = grid(ts.bounds, ts.cur, sc.tier_step);
        size_t pick = 0;
        auto at = std::find(taus.begin(), taus.end(), ts.warm);
        if (at != taus.end()) pick = (size_t)(at - taus.begin());
        else if ((at = std::find(taus.begin(), taus.end(), ts.cur)) != taus.end()) pick = (size_t)(at - taus.begin());
        for (size_t idx = 0; idx < taus.size(); idx++) {
            uint32_t tau = taus[idx];
            int x = b.binary();
            b.binaries++;
            b.initial.push_back({x, idx == pick ? 1.0 : 0.0});
            one += Expr::var(x);
            double mib = tau * total / 1000.0;
            level.e += Expr::var(x, mib);
            level.lo = std::min(level.lo, mib);
            level.hi = std::max(level.hi, mib);
            if (idx == pick) level.warm = mib;
            double slack = ts.bounds.second > tau ? (double)(ts.bounds.second - tau) : 0.0;
            objective += Expr::var(x, W_SLACK * slack + (tau != ts.cur ? W_CHANGE : 0.0));
            list.push_back({x, tau});
        }
        b.eq(one, 1.0);
        tier_vars.push_back(list);
        tier_mib.push_back(level);
    }

    // Per-step memory balance. Tiers are checked against the whole system's use (that is what
    // RLIMIT_FREEMEM does): normal allocations see what background held at the previous step, as in
    // the simulation, which grants in class order within a step. Background allocations refused by
    // the tier are bounded by incremental growth above `bg_prev` so already-held memory is never
    // retroactively reclaimed.
    double bg0 = 0.0;
    for (auto &m : ms)
        if (m.cls == Class::Background) bg0 += m.current / MIB;
    Tracked bg_prev = Tracked::constant(bg0);
    for (size_t t = 0; t < np; t++) {
        double dt = blocks[t].second;  // seconds this point stands for
        Tracked core = add(add(held[t][0], held[t][1]), Tracked::constant(other));
        Tracked o_n = b.refused(growth[t][1], sub(add(core, bg_prev), tier_mib[0]));
        Tracked u_all = add(core, held[t][2]);
        Tracked bg_grow = sub(held[t][2], bg_prev);
        bg_grow.lo = std::max(bg_grow.lo, 0.0);
        bg_grow.warm = std::max(bg_grow.warm, 0.0);
        Tracked o_b = b.refused(bg_grow, sub(sub(u_all, o_n), tier_mib[1]));
        Tracked in_use = sub(sub(u_all, o_n), o_b);
        bg_prev = sub(held[t][2], o_b);
        objective += o_n.e.scaled(dt * W_NORMAL) + o_b.e.scaled(dt * W_BACKGROUND);
        int over_var = -1;
        if (in_use.hi - total > 0.0) {
            over_var = b.var(0.0, INF);
            b.initial.push_back({over_var, std::max(in_use.warm - total, 0.0)});
            b.geq(Expr::var(over_var), in_use.e - Expr(total));
            objective += Expr::var(over_var, dt * W_CRITICAL);
        }
        if (in_use.hi + reserve - total > 0.0) {
            int shortv = b.var(0.0, INF);
            double clamped_warm = std::min(in_use.warm, total);
            b.initial.push_back({shortv, std::max(clamped_warm + reserve - total, 0.0)});
            // Subtract `over` so memory beyond `total` pays W_CRITICAL once instead of W_CRITICAL + W_RESERVE.
            Expr rhs = in_use.e + Expr(reserve - total);
            if (over_var >= 0) rhs -= Expr::var(over_var);
            b.geq(Expr::var(shortv), rhs);
            objective += Expr::var(shortv, dt * W_RESERVE);
        }
    }

    size_t n_vars = b.lo.size(), n_cons = b.cons.size(), binaries = b.binaries;
    uint64_t built_us = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    auto solve_start = std::chrono::steady_clock::now();
    SimResult current_result = simulate(obs, ms, current, cfg, current);
    SimResult warm_result = simulate(obs, ms, warm, cfg, current);
    Plan plan = warm;
    const char *status = "warm start fallback (solver limit)";
    double objective_value = warm_result.cost;
    SimResult best_result = warm_result;
    bool warm_kept = true;
    auto solved = run(b, objective, sc.time_limit_s, sc.mip_gap);
    if (solved) {
        // Read the plan back: the chosen option of every process, then of every tier.
        plan = Plan::keep(obs.tier_normal, obs.tier_background);
        const auto &values = solved->values;
        for (auto &c : choice) {
            double best = -std::numeric_limits<double>::max();
            size_t bi = 0;
            for (size_t j = 0; j < c.opts.size(); j++)
                if (values[(size_t)c.opts[j].first] > best) { best = values[(size_t)c.opts[j].first]; bi = j; }
            const Opt &o = c.opts[bi].second;
            if (!o.current) plan.caps.push_back({ms[c.model].pid, o.cap});
        }
        for (size_t c = 0; c < tier_vars.size(); c++) {
            double best = -std::numeric_limits<double>::max();
            uint32_t tau = 0;
            for (auto &xv : tier_vars[c])
                if (values[(size_t)xv.first] > best) { best = values[(size_t)xv.first]; tau = xv.second; }
            if (c == 0) plan.tier_normal = tau;
            else plan.tier_background = tau;
        }
        status = solved->status;
        objective_value = solved->objective;
        best_result = simulate(obs, ms, plan, cfg, current);
        warm_kept = false;
    }
    double solve_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - solve_start).count();
    // Guarantee the returned plan is never worse than the warm start under exact 1 s simulation.
    if (warm_result.cost + 1e-9 < best_result.cost) {
        plan = warm;
        best_result = warm_result;
        warm_kept = true;
    }
    double combos = 1.0;
    for (auto &c : choice) combos *= (double)c.opts.size();
    for (auto &l : tier_vars) combos *= (double)l.size();
    Value stats = obj({{"engine", SOLVER_ENGINE}, {"status", status}, {"objective", std::round(objective_value * 100.0) / 100.0},
                       {"variables", (unsigned long long)n_vars}, {"binaries", (unsigned long long)binaries},
                       {"constraints", (unsigned long long)n_cons}, {"processes", (unsigned long long)ms.size()},
                       {"decided", (unsigned long long)choice.size()}, {"policy_sets", combos}, {"time_points", (unsigned long long)np},
                       {"step_s", sc.step_s}, {"build_us", (unsigned long long)built_us}, {"solve_ms", std::round(solve_ms * 100.0) / 100.0},
                       {"time_limit_s", sc.time_limit_s}, {"warm_start", warm.to_json()}, {"warm_start_kept", warm_kept}});
    Outcome out;
    out.current = current;
    out.best = plan;
    out.current_result = current_result;
    out.best_result = best_result;
    out.candidates = combos >= 1.8e19 ? SIZE_MAX : (size_t)combos;
    out.models = std::move(ms);
    out.planner = "milp";
    out.stats = stats;
    return out;
}

} // namespace mg
