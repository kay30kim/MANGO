#include "optimizer.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include "util.hpp"

namespace mg {

Class parse_class(const std::string &s) {
    if (s == "critical") return Class::Critical;
    if (s == "normal") return Class::Normal;
    if (s == "background") return Class::Background;
    return Class::Unmanaged;
}

const char *class_name(Class c) {
    switch (c) {
    case Class::Critical: return "critical";
    case Class::Normal: return "normal";
    case Class::Background: return "background";
    default: return "unmanaged";
    }
}

const char *class_debug(Class c) {
    switch (c) {
    case Class::Critical: return "Critical";
    case Class::Normal: return "Normal";
    case Class::Background: return "Background";
    default: return "Unmanaged";
    }
}

double Observation::reserve(double floor) const {
    double crit = crit_exit_pct ? (double)total * *crit_exit_pct / 100.0 + 16.0 * MIB : 0.0;
    return std::max(floor, crit);
}

static uint64_t u(const Value &v, const char *k) { return v[k].u64_or(0); }

static Bounds bounds_of(const Value *start, const std::string &cls, Bounds d) {
    if (!start) return d;
    const Value *a = start->pointer("/config/tier_bounds/" + cls);
    if (!a || !a->is_array()) return d;
    auto lo = (*a)[0].as_u64(), hi = (*a)[1].as_u64();
    if (!lo || !hi) return d;
    return {(uint32_t)*lo, (uint32_t)*hi};
}

std::optional<Observation> observe(const std::vector<const Value *> &samples, const Value *start, double window_s) {
    if (samples.empty()) return std::nullopt;
    const Value &last = *samples.back();
    uint64_t t_last = u(last, "t_ns");
    uint64_t win = (uint64_t)(window_s * 1e9);
    uint64_t t_first = t_last > win ? t_last - win : 0;
    std::vector<const Value *> window;
    for (auto s : samples)
        if (u(*s, "t_ns") >= t_first) window.push_back(s);
    if (window.empty()) return std::nullopt;
    uint64_t t0 = u(*window.front(), "t_ns");
    const Value *procs = last.get("procs");
    if (!procs || !procs->is_array()) return std::nullopt;
    Observation o;
    for (auto &p : procs->items()) {
        ProcObs po;
        po.pid = p["pid"].i64_or(0);
        for (auto s : window) {
            double t = (double)(u(*s, "t_ns") - t0) / 1e9;
            for (auto &q : (*s)["procs"].items()) {
                auto qp = q["pid"].as_i64();
                if (qp && *qp == po.pid) {
                    po.series.push_back({t, u(q, "private")});
                    break;
                }
            }
        }
        po.name = p["name"].str_or("?");
        po.cls = parse_class(p["class"].str_or(""));
        po.is_protected = p["protected"].i64_or(0) != 0;
        po.cap = u(p, "cap");
        po.cap_reason = p["cap_reason"].str_or(u(p, "cap") > 0 ? "remote" : "none");
        po.leak = p["leak"].i64_or(0) != 0;
        o.procs.push_back(std::move(po));
    }
    const Value *tiers = last.get("tiers");
    o.t_ns = t_last;
    o.total = u(last, "total");
    o.free = u(last, "free");
    o.tier_normal = (uint32_t)(tiers ? u(*tiers, "normal") : 900);
    o.tier_background = (uint32_t)(tiers ? u(*tiers, "background") : 750);
    o.bounds_normal = bounds_of(start, "normal", {850, 950});
    o.bounds_background = bounds_of(start, "background", {600, 850});
    o.dry_run = last["dry_run"].as_bool().value_or(false);
    if (start) {
        const Value *c = start->pointer("/config/levels_pct_free/critical_exit");
        if (c) o.crit_exit_pct = c->as_f64();
    }
    return o;
}

double Model::want(double t) const {
    double ramp = current + slope * t;
    bool spiky = peak - current > 32.0 * MIB;
    return spiky ? std::max(ramp, peak) : ramp;
}

double Model::demand(double t, double c) const {
    double d = want(t);
    if (c > 0.0) return std::max(std::min(d, c), std::min(current, d));
    return d;
}

bool Model::pinned() const { return cap > 0.0 && current >= cap - 2.0 * MIB; }

bool Model::cappable() const {
    return (cls == Class::Normal || cls == Class::Background) && (cap == 0.0 || cap_reason == "remote");
}

Value Model::to_json() const {
    auto u = [](double x) { return (unsigned long long)std::max(x, 0.0); };  // as Rust `as u64` (x is never above 2^64)
    return obj({{"pid", (long long)pid}, {"name", name}, {"class", class_name(cls)}, {"current", u(current)},
                {"slope_bps", u(slope)}, {"peak", u(peak)}, {"cap", u(cap)},
                {"cap_reason", cap_reason}});
}

std::optional<Model> Model::from_json(const Value &v) {
    const Value *pid = v.get("pid"), *cls = v.get("class"), *cur = v.get("current");
    if (!pid || !pid->as_i64() || !cls || !cls->as_str() || !cur || !cur->as_f64()) return std::nullopt;
    Model m;
    m.cap = v["cap"].f64_or(0.0);
    m.cls = parse_class(*cls->as_str());
    m.slope = v["slope_bps"].f64_or(0.0);
    m.pid = *pid->as_i64();
    m.name = v["name"].str_or("?");
    m.current = *cur->as_f64();
    m.peak = v["peak"].f64_or(0.0);
    m.cap_reason = v["cap_reason"].str_or("none");
    m.freezable = m.cls == Class::Background && m.cap == 0.0 && m.slope > MIB;
    return m;
}

double slope(const std::vector<std::pair<double, uint64_t>> &series, double last_s) {
    double end = series.empty() ? 0.0 : series.back().first;
    std::vector<std::pair<double, double>> pts;
    for (auto &p : series)
        if (p.first >= end - last_s) pts.push_back({p.first, (double)p.second});
    if (pts.size() < 3) return 0.0;
    double t0 = pts.front().first, t1 = pts.back().first;
    auto at = [&](double t) {
        double v = pts[0].second;
        bool any = false;
        for (auto &p : pts) {
            if (p.first > t) break;
            v = p.second;
            any = true;
        }
        return any ? v : pts[0].second;
    };
    double edges[4] = {pts[0].second, at(t0 + (t1 - t0) / 3.0), at(t0 + 2.0 * (t1 - t0) / 3.0), pts.back().second};
    double growth = edges[3] - edges[0];
    if (growth > 0.0) {
        for (int i = 0; i < 3; i++)
            if (edges[i + 1] - edges[i] < growth / 6.0) return 0.0;
    }
    double n = (double)pts.size(), mx = 0, my = 0;
    for (auto &p : pts) { mx += p.first; my += p.second; }
    mx /= n;
    my /= n;
    double sxx = 0, sxy = 0;
    for (auto &p : pts) {
        sxx += (p.first - mx) * (p.first - mx);
        sxy += (p.first - mx) * (p.second - my);
    }
    return sxx <= 0.0 ? 0.0 : std::max(sxy / sxx, 0.0);
}

std::vector<Model> models(const Observation &obs) {
    std::vector<Model> out;
    for (auto &p : obs.procs) {
        if (p.is_protected || p.cls == Class::Unmanaged || p.series.empty()) continue;
        double current = (double)p.series.back().second;
        uint64_t pk = 0;
        for (auto &s : p.series) pk = std::max(pk, s.second);
        // A process held at its cap stops growing because of the cap, not because it stopped
        // wanting memory (censored demand): use its trend from before it reached the cap.
        std::optional<size_t> pinned_at;
        if (p.cap > 0 && current >= (double)p.cap - 2.0 * MIB) {
            for (size_t i = 0; i < p.series.size(); i++)
                if ((double)p.series[i].second >= (double)p.cap - 2.0 * MIB) { pinned_at = i; break; }
        }
        double s;
        if (pinned_at) {
            size_t n = std::min(*pinned_at, p.series.size() - 1) + 1;
            s = slope(std::vector<std::pair<double, uint64_t>>(p.series.begin(), p.series.begin() + (long)n), 10.0);
        } else s = slope(p.series, 10.0);
        Model m;
        m.pid = p.pid;
        m.name = p.name;
        m.cls = p.cls;
        m.current = current;
        m.slope = s;
        m.peak = (double)pk;
        m.cap = (double)p.cap;
        m.cap_reason = p.cap_reason;
        m.freezable = p.cls == Class::Background && p.cap == 0 && !p.leak && s > MIB;
        out.push_back(std::move(m));
    }
    return out;
}

std::optional<uint64_t> Plan::cap_for(int64_t pid) const {
    for (auto &c : caps)
        if (c.first == pid) return c.second;
    return std::nullopt;
}

double Plan::effective_cap(const Model &m) const {
    auto c = cap_for(m.pid);
    return c ? (double)*c : m.cap;
}

Value Plan::to_json() const {
    Array cs;
    for (auto &c : caps) cs.push_back(obj({{"pid", (long long)c.first}, {"cap", (unsigned long long)c.second}}));
    return obj({{"tier_normal", tier_normal}, {"tier_background", tier_background}, {"caps", Value(cs)}});
}

std::optional<Plan> Plan::from_json(const Value &v) {
    Plan p;
    for (auto &c : v["caps"].items()) {
        auto pid = c["pid"].as_i64();
        auto cap = c["cap"].as_u64();
        if (pid && cap) p.caps.push_back({*pid, *cap});
    }
    auto tn = v["tier_normal"].as_u64(), tb = v["tier_background"].as_u64();
    if (!v.get("tier_normal") || !tn || !v.get("tier_background") || !tb) return std::nullopt;
    p.tier_normal = (uint32_t)*tn;
    p.tier_background = (uint32_t)*tb;
    return p;
}

Value SimResult::to_json() const {
    auto r = [](const std::array<double, 3> &a) {
        Array out;
        for (double d : a) out.push_back(std::round(d * 10.0) / 10.0);
        return Value(out);
    };
    return obj({{"min_free", (unsigned long long)std::max(min_free, 0.0)}, {"cost", std::round(cost * 100.0) / 100.0},
                {"deficit_mib_s", r(deficit_mib_s)}, {"budget_mib_s", r(budget_mib_s)}});
}

double class_weight(Class c) {
    switch (c) {
    case Class::Critical: return W_CRITICAL;
    case Class::Normal: return W_NORMAL;
    default: return W_BACKGROUND;
    }
}

static std::vector<size_t> sim_order(const std::vector<Model> &ms) {
    std::vector<size_t> order(ms.size());
    for (size_t i = 0; i < ms.size(); i++) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (ms[a].cls != ms[b].cls) return ms[a].cls < ms[b].cls;
        return ms[a].name < ms[b].name;
    });
    return order;
}

static double tier_limit(Class c, const Plan &plan, double total) {
    switch (c) {
    case Class::Critical: return total;
    case Class::Normal: return plan.tier_normal * total / 1000.0;
    default: return plan.tier_background * total / 1000.0;
    }
}

static void finish_cost(SimResult &r, const Observation &obs, const std::vector<Model> &ms, const Plan &plan, const Plan &current, double shortfall) {
    unsigned changes = (plan.tier_normal != current.tier_normal) + (plan.tier_background != current.tier_background);
    for (auto &c : plan.caps)
        for (auto &m : ms)
            if (m.pid == c.first) {
                if (m.cap != (double)c.second) changes++;
                break;
            }
    auto sat = [](uint32_t a, uint32_t b) { return a > b ? a - b : 0u; };
    double slack = (double)(sat(obs.bounds_normal.second, plan.tier_normal) + sat(obs.bounds_background.second, plan.tier_background));
    double held_back = W_BUDGET * (W_CRITICAL * r.budget_mib_s[0] + W_NORMAL * r.budget_mib_s[1] + W_BACKGROUND * r.budget_mib_s[2]);
    r.cost = W_CRITICAL * r.deficit_mib_s[0] + W_NORMAL * r.deficit_mib_s[1] + W_BACKGROUND * r.deficit_mib_s[2] + held_back +
             W_RESERVE * shortfall + W_CHANGE * changes + W_SLACK * slack;
}

SimResult simulate_trajectories(const Observation &obs, const std::vector<Model> &ms, const std::vector<std::vector<double>> &wants,
                                const Plan &plan, const Settings &cfg, const Plan &current) {
    double total = (double)obs.total;
    double used = (double)(obs.total - std::min(obs.free, obs.total));
    double managed = 0;
    for (auto &m : ms) managed += m.current;
    double other = std::max(used - managed, 0.0);
    auto order = sim_order(ms);
    std::vector<double> held;
    for (size_t idx : order) held.push_back(ms[idx].current);
    SimResult r;
    r.min_free = total - used;
    double shortfall = 0.0;
    for (size_t step = 1; step <= cfg.horizon_s; step++) {
        for (size_t pos = 0; pos < order.size(); pos++) {
            const Model &m = ms[order[pos]];
            size_t idx = order[pos];
            double raw_want = idx < wants.size() && step - 1 < wants[idx].size() ? wants[idx][step - 1] : m.want((double)step);
            double cap = plan.effective_cap(m);
            double capped = cap > 0.0 ? std::min(raw_want, cap) : raw_want;
            r.budget_mib_s[std::min((size_t)m.cls, (size_t)2)] += std::max(raw_want - capped, 0.0) / MIB;
            // On QNX, RLIMIT_DATA never instantaneously reclaims already-held RAM.
            double want = std::max(capped, std::min(held[pos], raw_want));
            if (want <= held[pos]) {
                held[pos] = want;
                continue;
            }
            double used_now = other;
            for (double h : held) used_now += h;
            double room = std::max(std::min(tier_limit(m.cls, plan, total), total) - used_now, 0.0);
            double grant = std::min(want - held[pos], room);
            held[pos] += grant;
            r.deficit_mib_s[std::min((size_t)m.cls, (size_t)2)] += (want - held[pos]) / MIB;
        }
        double free = total - other;
        for (double h : held) free -= h;
        r.min_free = std::min(r.min_free, free);
        shortfall += std::max((cfg.reserve_bytes - free) / MIB, 0.0);
    }
    finish_cost(r, obs, ms, plan, current, shortfall);
    return r;
}

SimResult simulate(const Observation &obs, const std::vector<Model> &ms, const Plan &plan, const Settings &cfg, const Plan &current) {
    double total = (double)obs.total;
    double used = (double)(obs.total - std::min(obs.free, obs.total));
    double managed = 0;
    for (auto &m : ms) managed += m.current;
    double other = std::max(used - managed, 0.0);
    auto order = sim_order(ms);
    std::vector<double> held;
    for (size_t idx : order) held.push_back(ms[idx].current);
    SimResult r;
    r.min_free = total - used;
    double shortfall = 0.0;  // MiB*s below the reserve
    for (uint32_t step = 1; step <= cfg.horizon_s; step++) {
        double t = step;
        for (size_t i = 0; i < order.size(); i++) {
            const Model &m = ms[order[i]];
            double want = m.demand(t, plan.effective_cap(m));
            r.budget_mib_s[std::min((size_t)m.cls, (size_t)2)] += std::max(m.want(t) - want, 0.0) / MIB;
            if (want <= held[i]) {
                held[i] = want;
                continue;
            }
            double used_now = other;
            for (double h : held) used_now += h;
            double room = std::max(std::min(tier_limit(m.cls, plan, total), total) - used_now, 0.0);
            double grant = std::min(want - held[i], room);
            held[i] += grant;
            r.deficit_mib_s[std::min((size_t)m.cls, (size_t)2)] += (want - held[i]) / MIB;
        }
        double free = total - other;
        for (double h : held) free -= h;
        r.min_free = std::min(r.min_free, free);
        shortfall += std::max((cfg.reserve_bytes - free) / MIB, 0.0);
    }
    // Changes a planner would make. Caps that also cut the process below what it wants count as
    // deficit already, so a cap pays only W_CHANGE here.
    finish_cost(r, obs, ms, plan, current, shortfall);
    return r;
}

std::vector<uint32_t> grid(Bounds b, uint32_t current, uint32_t step) {
    std::vector<uint32_t> v;
    for (uint32_t t = b.first; t <= b.second; t += step) {
        v.push_back(t);
        if (step == 0) break;
    }
    if (std::find(v.begin(), v.end(), b.second) == v.end()) v.push_back(b.second);
    if (current >= b.first && current <= b.second && std::find(v.begin(), v.end(), current) == v.end()) v.push_back(current);
    return v;
}

Outcome optimize(const Observation &obs, const Settings &cfg) { return optimize_models(obs, models(obs), cfg); }

Outcome optimize_models(const Observation &obs, std::vector<Model> ms, const Settings &cfg) {
    Plan current = Plan::keep(obs.tier_normal, obs.tier_background);
    SimResult current_result = simulate(obs, ms, current, cfg, current);
    std::vector<const Model *> freezable;
    for (auto &m : ms)
        if (m.freezable) freezable.push_back(&m);
    std::stable_sort(freezable.begin(), freezable.end(), [](const Model *a, const Model *b) { return b->slope < a->slope; });
    if (freezable.size() > 3) freezable.resize(3);
    Plan best = current;
    SimResult best_result = current_result;
    size_t candidates = 0;
    for (uint32_t tn : grid(obs.bounds_normal, obs.tier_normal, 25)) {
        for (uint32_t tb : grid(obs.bounds_background, obs.tier_background, 50)) {
            for (uint32_t mask = 0; mask < (1u << freezable.size()); mask++) {
                Plan plan{tn, tb, {}};
                for (size_t i = 0; i < freezable.size(); i++)
                    if (mask & (1u << i)) plan.caps.push_back({freezable[i]->pid, (uint64_t)(freezable[i]->current + MIB)});
                SimResult r = simulate(obs, ms, plan, cfg, current);
                candidates++;
                if (r.cost + 1e-9 < best_result.cost) {
                    best = plan;
                    best_result = r;
                }
            }
        }
    }
    Outcome o;
    o.current = current;
    o.best = best;
    o.current_result = current_result;
    o.best_result = best_result;
    o.candidates = candidates;
    o.models = std::move(ms);
    o.planner = "grid";
    return o;
}

static std::string mibs(double x) { return sfmt("%.0f", x / MIB); }

std::vector<Proposal> proposals(const Observation &, const Outcome &out) {
    double gain = out.current_result.cost - out.best_result.cost;
    if (gain < 10.0 || gain < 0.05 * out.current_result.cost) return {};
    std::string why = sfmt("%s: next 30 s min free %s -> %s MiB, deficit normal %.0f -> %.0f MiB*s, background %.0f -> %.0f MiB*s, cost %.0f -> %.0f",
                           out.planner.c_str(), mibs(out.current_result.min_free).c_str(), mibs(out.best_result.min_free).c_str(),
                           out.current_result.deficit_mib_s[1], out.best_result.deficit_mib_s[1], out.current_result.deficit_mib_s[2],
                           out.best_result.deficit_mib_s[2], out.current_result.cost, out.best_result.cost);
    // Order matters because the guards allow only a few changes per cycle: contain growth first,
    // then tighten tiers, then relax tiers, and remove caps last (never relax without the
    // tightening that pays for it).
    std::vector<std::pair<int64_t, Proposal>> tiers;
    if (out.best.tier_normal != out.current.tier_normal)
        tiers.push_back({(int64_t)out.best.tier_normal - (int64_t)out.current.tier_normal,
                         {"tier:normal", sfmt("set-tier normal %u", out.best.tier_normal), why}});
    if (out.best.tier_background != out.current.tier_background)
        tiers.push_back({(int64_t)out.best.tier_background - (int64_t)out.current.tier_background,
                         {"tier:background", sfmt("set-tier background %u", out.best.tier_background), why}});
    std::stable_sort(tiers.begin(), tiers.end(), [](auto &a, auto &b) { return a.first < b.first; });
    std::vector<std::pair<double, Proposal>> caps;
    std::vector<Proposal> removals;
    for (auto &pc : out.best.caps) {
        int64_t pid = pc.first;
        uint64_t cap = pc.second;
        const Model *m = nullptr;
        for (auto &x : out.models)
            if (x.pid == pid) { m = &x; break; }
        if (!m) continue;
        if (m->cap == (double)cap) continue;  // already in force
        if (cap == 0) {
            removals.push_back({sfmt("pid:%lld", (long long)pid), sfmt("set-proc %lld cap=none", (long long)pid),
                                sfmt("%s no longer needs its cap of %s MiB | %s", m->name.c_str(), mibs(m->cap).c_str(), why.c_str())});
            continue;
        }
        double headroom = (double)cap - m->current;
        std::string what = headroom <= 1.5 * MIB ? sfmt("freeze at %s MiB", mibs(m->current).c_str())
                                                 : sfmt("budget %s MiB (%s MiB above now)", mibs((double)cap).c_str(), mibs(headroom).c_str());
        // say what the model saw: a trend, a recurring peak, or neither
        std::string seen;
        if (m->slope > 0.5 * MIB) seen = sfmt("%s grows %.1f MiB/s", m->name.c_str(), m->slope / MIB);
        else if (m->peak - m->current > 32.0 * MIB) seen = sfmt("%s peaks at %s MiB", m->name.c_str(), mibs(m->peak).c_str());
        else seen = m->name;
        caps.push_back({headroom, {sfmt("pid:%lld", (long long)pid), sfmt("set-proc %lld cap=%llu", (long long)pid, (unsigned long long)cap),
                                   seen + "; " + what + " | " + why}});
    }
    std::stable_sort(caps.begin(), caps.end(), [](auto &a, auto &b) { return a.first < b.first; });
    std::vector<Proposal> v;
    for (auto &c : caps) v.push_back(c.second);
    for (auto &t : tiers) v.push_back(t.second);
    for (auto &r : removals) v.push_back(r);
    return v;
}

Status validate(const Observation &obs, const std::vector<Model> &ms, const Plan &plan) {
    auto inside = [](uint32_t t, Bounds b) { return t >= b.first && t <= b.second; };
    if (!inside(plan.tier_normal, obs.bounds_normal) || !inside(plan.tier_background, obs.bounds_background))
        return Status::err(sfmt("tiers %u/%u outside their bounds", plan.tier_normal, plan.tier_background));
    for (auto &pc : plan.caps) {
        const Model *m = nullptr;
        for (auto &x : ms)
            if (x.pid == pc.first) { m = &x; break; }
        if (!m) return Status::err(sfmt("pid %lld is not a managed process", (long long)pc.first));
        if (!m->cappable()) return Status::err(sfmt("%s (%s) may not be capped by a planner", m->name.c_str(), class_name(m->cls)));
        if (pc.second > 0 && (double)pc.second < 4.0 * MIB)
            return Status::err(sfmt("cap %llu for %s is below 4 MiB", (unsigned long long)pc.second, m->name.c_str()));
        if (pc.second > 0 && (double)pc.second < m->current)
            return Status::err(sfmt("cap %llu for %s is below current usage (%llu) \xE2\x80\x94 QNX RLIMIT_DATA does not reclaim held memory",
                                    (unsigned long long)pc.second, m->name.c_str(), (unsigned long long)m->current));
    }
    return ok_status();
}

std::vector<Verdict> Guards::check(const Observation &obs, const std::vector<Proposal> &props, double now_s) {
    size_t sent = 0;
    std::vector<Verdict> out;
    for (auto &p : props) {
        auto reject = [&](std::string why) { out.push_back(Verdict{false, std::move(why)}); };
        if (starts_with(p.target, "pid:")) {
            auto pid = parse_i64(p.target.substr(4));
            if (pid) {
                const ProcObs *q = nullptr;
                for (auto &x : obs.procs)
                    if (x.pid == *pid) { q = &x; break; }
                if (!q) { reject("process is gone"); continue; }
                if (q->is_protected || q->cls == Class::Critical || q->cls == Class::Unmanaged) {
                    reject(sfmt("%s is %s/protected; never changed by a planner", q->name.c_str(), class_debug(q->cls)));
                    continue;
                }
                if (q->cap > 0 && q->cap_reason != "remote" && q->cap_reason != "none") {
                    reject(sfmt("%s has a %s cap from memgov's rules; planners leave it alone", q->name.c_str(), q->cap_reason.c_str()));
                    continue;
                }
            }
        }
        if (starts_with(p.command, "set-tier ")) {
            auto words = split_ws(p.command.substr(9));
            if (words.size() > 1) {
                auto t = parse_u64(words[1]);
                if (t && *t <= 0xFFFFFFFFu) {
                    Bounds b = p.target == "tier:normal" ? obs.bounds_normal : obs.bounds_background;
                    if (*t < b.first || *t > b.second) {
                        reject(sfmt("tier %llu outside [%u, %u]", (unsigned long long)*t, b.first, b.second));
                        continue;
                    }
                }
            }
        }
        bool cooling = false;
        for (auto &l : last_)
            if (l.first == p.target && now_s - l.second < cooldown_s) {
                reject(sfmt("cooldown: %s changed %.0f s ago", p.target.c_str(), now_s - l.second));
                cooling = true;
                break;
            }
        if (cooling) continue;
        if (sent >= max_per_cycle) {
            reject(sfmt("rate limit: %zu changes per cycle", max_per_cycle));
            continue;
        }
        sent++;
        last_.erase(std::remove_if(last_.begin(), last_.end(), [&](auto &l) { return l.first == p.target; }), last_.end());
        last_.push_back({p.target, now_s});
        out.push_back(Verdict{true, ""});
    }
    return out;
}

} // namespace mg
