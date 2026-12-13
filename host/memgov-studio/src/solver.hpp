// MILP policy solver: picks the class tiers and a RAM budget (RLIMIT_DATA cap) for every normal
// and background process at once, by solving a mixed-integer linear program with HiGHS.
//
// Why a MILP: the decision is discrete (one budget level per process, one tier per class) and the
// effects add up linearly (memory held, deficits, reserve shortfall), so it is a time-indexed,
// multiple-choice knapsack. The grid search in optimizer.cpp enumerates 2^k freeze subsets with
// k <= 3; the MILP prices a budget level for every process at once (see `memgov-studio bench`).
//
// Model, over the same horizon and with the same cost weights as `simulate()` (memory in MiB,
// 1 s steps t = 1..H):
//   y[p,k]  binary, process p gets budget option k (keep what it has, no cap, or current +
//           1/8/32/64/128/256 MiB); exactly one per process. a[p,k,t] = min(wanted[p,t], budget_k)
//           is precomputed, so what p holds is linear in y.
//   x[c,j]  binary, class c (normal, background) gets tier option j; exactly one per class.
//   For each t, with U_n = other + critical + normal held and U = U_n + background held:
//     o_c[t] = min(G_c[t], max(0, U_c[t] - tier_c * total))   memory class c is refused because
//              the system is above its tier (G_c = growth class c asks for above what it holds
//              now); encoded exactly with two binaries and big-M bounds computed per step.
//     A[t]   = U[t] - o_n[t] - o_b[t]                          what is actually in use
//     u[t] >= reserve - (total - A[t])                         reserve shortfall
//     z[t] >= A[t] - total                                     memory nobody can get: critical
//   minimise   sum W_class * o_c + W_BUDGET * W_class * (memory a budget holds back)
//            + W_RESERVE * u + W_CRITICAL * z + W_CHANGE per changed setting + W_SLACK * slack.
// HiGHS is warm-started with a known plan (the grid search's best), so it always has a feasible
// answer and the time limit can only cut improvements, never the answer itself. The result is then
// scored by `simulate()` like every other plan; the solver never sends anything itself.
#pragma once
#include <vector>

#include "optimizer.hpp"
#include "util.hpp"

namespace mg {

extern const char *const SOLVER_ENGINE;

struct SolverConfig {
    double time_limit_s = 0.8;  // HiGHS returns the best plan found so far when it is reached
    std::vector<double> budget_steps_mib{1.0, 8.0, 32.0, 64.0, 128.0, 256.0};  // above current usage (1 MiB = freeze)
    uint32_t tier_step = 25;
    // The MILP looks at the horizon every `step_s` seconds (costs are scaled by it); the plan it
    // returns is then scored second by second by the simulation.
    uint32_t step_s = 3;
    double mip_gap = 0.005;  // relative MIP gap at which HiGHS may stop
};

// Solves one planning problem. `warm` is a plan to start from (usually the grid search's best);
// without one HiGHS starts from the current policy. A solver failure is returned as an error; the
// controller treats it as a failed solver and falls back.
Result<Outcome> solve(const Observation &obs, const Settings &cfg, const SolverConfig &sc, const Plan *warm);

} // namespace mg
