// Policy model, simulator and the grid-search planner.
//
// From the recent samples it fits a small model of every managed process (current usage, recent
// growth rate, recurring peak, cap) and simulates the next `horizon_s` seconds under a policy set.
// A policy set (`Plan`) is:
//   - the RLIMIT_FREEMEM tier of the normal class and of the background class, and
//   - RLIMIT_DATA caps for some normal or background processes (a freeze is a cap at the current
//     usage; cap 0 removes a cap a controller set before).
// `simulate()` is the single judge: the MILP solver (solver.cpp), this grid search and any external
// advisor all propose plans, and every plan is scored by the same simulation before it is sent.
// The grid search tries every tier pair and every subset of up to 3 growing background processes
// to freeze; it is the fast heuristic baseline and what the mock advisor answers with.
//
// The simulation grants memory in priority order (critical, normal, background), each class up to
// its tier, and integrates the memory each class wanted but could not get.
//
// Cost (lower is better):
//   1000 x critical deficit (MiB*s) + 10 x normal deficit + 1 x background deficit
//   + 0.25 x the same class weights for memory a planned cap denies (a budget the process knows
//     about is cheaper than an allocation failing at random, but it is not free)
//   + 50 x reserve shortfall (MiB*s spent with less than `reserve_bytes` free)
//   + 2 per changed setting + 0.05 per tier tenth-percent below its class maximum
// so a planner protects the critical process first, then keeps the reserve, then picks the loosest
// policy with the fewest changes. Planners only propose; the host guards below and memgov's own
// guards decide what is applied.
#pragma once
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"
#include "util.hpp"

namespace mg {

constexpr double MIB = 1024.0 * 1024.0;

enum class Class { Critical = 0, Normal = 1, Background = 2, Unmanaged = 3 };
Class parse_class(const std::string &s);
const char *class_name(Class c);
const char *class_debug(Class c);  // the Rust Debug spelling ("Critical"), used in guard messages

struct ProcObs {
    int64_t pid = 0;
    std::string name;
    Class cls = Class::Unmanaged;
    bool is_protected = false;
    uint64_t cap = 0;
    // who set the cap: "remote" (a controller), "leak" or "pressure" (memgov's rules), "none"
    std::string cap_reason = "none";
    bool leak = false;
    // (seconds since the window start, private bytes)
    std::vector<std::pair<double, uint64_t>> series;
};

using Bounds = std::pair<uint32_t, uint32_t>;

struct Observation {
    uint64_t t_ns = 0, total = 0, free = 0;
    uint32_t tier_normal = 900, tier_background = 750;
    Bounds bounds_normal{850, 950}, bounds_background{600, 850};
    bool dry_run = false;
    // memgov's CRITICAL exit level, % of RAM free (from its start event), if known
    std::optional<double> crit_exit_pct;
    std::vector<ProcObs> procs;

    // The reserve planners keep free: at least `floor`, and never less than memgov's CRITICAL exit
    // level plus 16 MiB, so that a forecast error of a few MiB does not land the system in CRITICAL.
    double reserve(double floor) const;
};

// Builds an observation from the samples of the last `window_s` seconds.
std::optional<Observation> observe(const std::vector<const Value *> &samples, const Value *start, double window_s);

// What a planner expects one process to want.
struct Model {
    int64_t pid = 0;
    std::string name;
    Class cls = Class::Unmanaged;
    double current = 0;
    double slope = 0;  // bytes per second over the last 10 s (never negative)
    double peak = 0;   // highest usage in the window
    double cap = 0;
    // "remote" caps may be changed by a planner; "leak" and "pressure" caps belong to memgov
    std::string cap_reason = "none";
    bool freezable = false;

    double want(double t) const;              // what it would hold at time t with no cap at all
    double demand(double t, double cap) const;  // under `cap` (0 = none); a cap never reclaims held RAM
    bool pinned() const;                      // usage is at its cap: demand is censored
    bool cappable() const;                    // a planner may set or remove its cap
    Value to_json() const;
    static std::optional<Model> from_json(const Value &v);
};

// Growth rate over the last `last_s` seconds (least squares, never negative; sustained growth only).
double slope(const std::vector<std::pair<double, uint64_t>> &series, double last_s);
std::vector<Model> models(const Observation &obs);

struct Plan {
    uint32_t tier_normal = 0, tier_background = 0;
    // (pid, new RLIMIT_DATA cap in bytes); 0 removes the cap. Processes not listed keep theirs.
    std::vector<std::pair<int64_t, uint64_t>> caps;

    static Plan keep(uint32_t tn, uint32_t tb) { return Plan{tn, tb, {}}; }
    std::optional<uint64_t> cap_for(int64_t pid) const;
    double effective_cap(const Model &m) const;
    Value to_json() const;
    static std::optional<Plan> from_json(const Value &v);
    bool operator==(const Plan &o) const { return tier_normal == o.tier_normal && tier_background == o.tier_background && caps == o.caps; }
};

struct SimResult {
    std::array<double, 3> deficit_mib_s{};  // memory refused by the system (tiers, exhaustion), per class
    std::array<double, 3> budget_mib_s{};   // memory a planned cap holds back, per class
    double min_free = 0;
    double cost = 0;
    Value to_json() const;
};

struct Settings {
    uint32_t horizon_s = 30;
    double reserve_bytes = 128.0 * MIB;
};

// Cost weights, shared with the MILP so both optimize the same thing.
constexpr double W_CRITICAL = 1000.0;
constexpr double W_NORMAL = 10.0;
constexpr double W_BACKGROUND = 1.0;
constexpr double W_RESERVE = 50.0;
constexpr double W_CHANGE = 2.0;
constexpr double W_SLACK = 0.05;
constexpr double W_BUDGET = 0.25;  // fraction of the class weight charged for memory a cap holds back
double class_weight(Class c);

// Simulates a policy with per-model demand trajectories wants[model][step - 1] (bytes wanted at each
// 1 s step); a missing trajectory falls back to the model's own forecast.
SimResult simulate_trajectories(const Observation &obs, const std::vector<Model> &ms, const std::vector<std::vector<double>> &wants,
                                const Plan &plan, const Settings &cfg, const Plan &current);
SimResult simulate(const Observation &obs, const std::vector<Model> &ms, const Plan &plan, const Settings &cfg, const Plan &current);

std::vector<uint32_t> grid(Bounds bounds, uint32_t current, uint32_t step);

struct Outcome {
    Plan current, best;
    SimResult current_result, best_result;
    size_t candidates = 0;
    std::vector<Model> models;
    std::string planner;  // "grid", "milp", "advisor", ...
    Value stats = Value::object();
};

Status validate(const Observation &obs, const std::vector<Model> &ms, const Plan &plan);
Outcome optimize(const Observation &obs, const Settings &cfg);
Outcome optimize_models(const Observation &obs, std::vector<Model> ms, const Settings &cfg);

// One change for memgov, as a memgovctl command line plus a human-readable reason.
struct Proposal {
    std::string target, command, reason;
};
std::vector<Proposal> proposals(const Observation &obs, const Outcome &out);

// Host-side guards, applied before anything is sent (memgov applies its own as well).
struct Verdict {
    bool send = false;
    std::string reason;  // why it was rejected
};

class Guards {
public:
    size_t max_per_cycle = 2;
    double cooldown_s = 15.0;
    std::vector<Verdict> check(const Observation &obs, const std::vector<Proposal> &props, double now_s);

private:
    std::vector<std::pair<std::string, double>> last_;
};

} // namespace mg
