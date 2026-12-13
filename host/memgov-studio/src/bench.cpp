// `memgov-studio bench`: the planners side by side on preloaded synthetic cases (no target needed).
// Every plan is scored by the same simulation; times are wall clock on this machine.
#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>

#include "commands.hpp"
#include "optimizer.hpp"
#include "solver.hpp"

namespace mg {
namespace bench {

using Clock = std::chrono::steady_clock;

static std::vector<std::pair<double, uint64_t>> series(const std::function<double(double)> &f) {
    std::vector<std::pair<double, uint64_t>> v;
    for (int i = 0; i < 32; i++) {
        double t = i * 0.5;
        v.push_back({t, (uint64_t)(std::max(f(t), 0.0) * MIB)});
    }
    return v;
}

static ProcObs p(int64_t pid, const std::string &name, Class cls, std::vector<std::pair<double, uint64_t>> s) {
    ProcObs q;
    q.pid = pid;
    q.name = name;
    q.cls = cls;
    q.series = std::move(s);
    return q;
}

struct Case {
    const char *name, *what;
    Observation obs;
};

// Free RAM is 1024 MiB minus 220 MiB of system memory minus what the listed processes hold.
static Observation mk(std::vector<ProcObs> procs, Bounds tiers) {
    double used = 0;
    for (auto &q : procs) used += (double)q.series.back().second / MIB;
    Observation o;
    o.total = (uint64_t)(1024.0 * MIB);
    o.free = (uint64_t)(std::max(1024.0 - 220.0 - used, 0.0) * MIB);  // none left when they hold more
    o.tier_normal = tiers.first;
    o.tier_background = tiers.second;
    o.procs = std::move(procs);
    return o;
}

static std::vector<Case> cases() {
    auto cluster = [] { return p(1, "cluster", Class::Critical, series([](double) { return 6.0; })); };
    auto camera = [] { return p(2, "camera-pipeline", Class::Critical, series([](double) { return 48.0; })); };
    auto nav = [] { return p(3, "nav-cache", Class::Normal, series([](double t) { return ((int64_t)t / 4) % 2 == 0 ? 161.0 : 1.0; })); };
    std::vector<ProcObs> many{cluster()};
    for (int i = 0; i < 40; i++) {
        Class c = i % 3 == 0 ? Class::Normal : Class::Background;
        double base = 4.0 + i % 7, rate = (i % 4) * 0.6;
        many.push_back(p(100 + i, sfmt("app-%02d", i), c, series([=](double t) { return base + rate * t; })));
    }
    std::vector<ProcObs> ten{cluster(), camera()};
    for (int i = 0; i < 10; i++) {
        Class c = i % 2 == 0 ? Class::Normal : Class::Background;
        double base = 10.0 + 6.0 * i, rate = i % 3 == 0 ? 3.0 : 0.5;
        ten.push_back(p(200 + i, sfmt("svc-%d", i), c, series([=](double t) { return base + rate * t; })));
    }
    return {
        {"quiet", "nothing grows", mk({cluster(), camera(), p(3, "nav-cache", Class::Normal, series([](double) { return 20.0; }))}, {900, 750})},
        {"fast-leak", "a background leak at 20 MiB/s",
         mk({cluster(), p(4, "media-indexer", Class::Background, series([](double t) { return 30.0 + 20.0 * t; }))}, {900, 750})},
        {"slow-leak", "a 5 MiB/s leak, below the rules' detector",
         mk({cluster(), camera(), p(5, "plugin-host", Class::Background, series([](double t) { return 220.0 + 5.0 * t; }))}, {900, 750})},
        {"leak-and-ota", "a leak while an OTA buffer holds 420 MiB",
         mk({cluster(), p(4, "media-indexer", Class::Background, series([](double t) { return 20.0 + 20.0 * t; })),
             p(6, "ota-update", Class::Background, series([](double) { return 420.0; }))},
            {900, 750})},
        {"two-growers", "map update and browser grow 8 MiB/s each",
         mk({cluster(), camera(), p(7, "map-updater", Class::Background, series([](double t) { return 120.0 + 8.0 * t; })),
             p(8, "browser", Class::Background, series([](double t) { return 140.0 + 8.0 * t; }))},
            {900, 850})},
        {"spike-full-bg", "nav-cache spikes 160 MiB, background holds 480 MiB",
         mk({cluster(), nav(), p(6, "ota-update", Class::Background, series([](double) { return 480.0; }))}, {950, 850})},
        {"twelve-apps", "12 processes, some growing", mk(ten, {900, 750})},
        {"forty-apps", "41 processes, many growing", mk(many, {900, 750})},
    };
}

static Value row(const std::string &label, const Outcome &out, const SimResult &which, double us, double reserve) {
    bool cur = label == "current policy";
    size_t caps = 0;
    for (auto &c : out.best.caps)
        if (c.second > 0) caps++;
    return obj({{"planner", label}, {"cost", std::round(which.cost * 10.0) / 10.0}, {"min_free_mib", std::round(which.min_free / MIB * 10.0) / 10.0},
                {"critical_deficit_mib_s", std::round(which.deficit_mib_s[0] * 10.0) / 10.0}, {"keeps_reserve", which.min_free >= reserve},
                {"caps", (unsigned long long)(cur ? 0 : caps)},
                {"tiers", cur ? sfmt("%u/%u", out.current.tier_normal, out.current.tier_background) : sfmt("%u/%u", out.best.tier_normal, out.best.tier_background)},
                {"time_us", std::round(us)}});
}

std::vector<Value> run() {
    Settings s;
    SolverConfig sc;
    std::vector<Value> out;
    for (auto &c : cases()) {
        auto t = Clock::now();
        Outcome grid = optimize(c.obs, s);
        double grid_us = std::chrono::duration<double, std::micro>(Clock::now() - t).count();
        t = Clock::now();
        auto milp = solve(c.obs, s, sc, &grid.best);
        double milp_us = std::chrono::duration<double, std::micro>(Clock::now() - t).count();
        Array rows{row("current policy", grid, grid.current_result, 0.0, s.reserve_bytes), row("grid search", grid, grid.best_result, grid_us, s.reserve_bytes)};
        if (milp) {
            const Outcome &m = milp.value();
            Value r = row(SOLVER_ENGINE, m, m.best_result, milp_us, s.reserve_bytes);
            r["including_grid_us"] = Value(std::round(grid_us + milp_us));
            r["status"] = m.stats["status"];
            r["binaries"] = m.stats["binaries"];
            r["policy_sets"] = m.stats["policy_sets"];
            rows.push_back(r);
        } else
            rows.push_back(obj({{"planner", SOLVER_ENGINE}, {"error", milp.error()}}));
        out.push_back(obj({{"case", c.name}, {"what", c.what}, {"processes", (unsigned long long)c.obs.procs.size()},
                           {"grid_candidates", (unsigned long long)grid.candidates}, {"rows", Value(rows)}}));
    }
    return out;
}

void print(const std::vector<Value> &results) {
    std::cout << "| Case | Planner | Cost | Min free (30 s) | Keeps 128 MiB reserve | Critical deficit | Caps | Tiers | Time incl. warm start |\n";
    std::cout << "|---|---|---|---|---|---|---|---|---|\n";
    for (auto &c : results) {
        size_t i = 0;
        for (auto &r : c["rows"].items()) {
            std::string cs = i++ == 0 ? "**" + c["case"].str_or("") + "** (" + c["processes"].dump() + " procs): " + c["what"].str_or("") : "";
            if (r.get("error")) {
                std::cout << "| " << cs << " | " << r["planner"].str_or("") << " | error: " << r["error"].str_or("") << " | | | | | | |\n";
                continue;
            }
            auto t = r["including_grid_us"].as_f64();
            if (!t) t = r["time_us"].as_f64();
            std::string time = !t || *t == 0.0 ? "-" : *t < 1000.0 ? sfmt("%.0f us", *t) : sfmt("%.1f ms", *t / 1000.0);
            auto st = r["status"].as_str();
            std::cout << "| " << cs << " | " << r["planner"].str_or("") << " | " << r["cost"].dump() << " | " << r["min_free_mib"].dump() << " MiB | "
                      << (r["keeps_reserve"] == true ? "yes" : "no") << " | " << r["critical_deficit_mib_s"].dump() << " MiB*s | " << r["caps"].dump()
                      << " | " << r["tiers"].str_or("") << " | " << time << (st ? " (" + *st + ")" : "") << " |\n";
        }
    }
}

} // namespace bench
} // namespace mg
