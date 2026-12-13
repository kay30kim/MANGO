// The fallback ladder: who is in control of memgov's policies right now.
//
//   1. AI advisor    an advisor program proposes plans; the solver checks them
//   2. Solver        the MILP solver (solver.cpp) plans alone
//   3. memgov rules  no host control: the studio releases its lease, memgov undoes the controller's
//                    tiers and caps and its own rules decide (also what happens when the studio
//                    hangs or the link drops: the lease simply expires)
//   4. plain QNX     memgov itself died or hung: memgov-guard clears the limits it left behind and
//                    restarts it (target side; the studio only reports it)
//
// A failure at one level (no answer before the deadline, an error, an exception, an invalid plan)
// moves control one level down at once. After `retry_s` the level above is probed once; if it
// answers, control moves back up, otherwise the next probe waits twice as long (at most 8 x retry_s).
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

#include "json.hpp"
#include "util.hpp"

namespace mg {

enum class Level { Advisor = 0, Solver = 1, Rules = 2, Plain = 3 };
const char *level_name(Level l);
const char *level_label(Level l);

struct Ladder {
    Level top = Level::Solver;  // the highest level configured (Advisor only with an advisor)
    Level active = Level::Solver;
    double retry_s = 10.0;
    double wait_s = 10.0;
    std::optional<double> retry_at;
    std::string last_reason;

    Ladder() = default;
    Ladder(Level top, double retry_s) : top(top), active(top), retry_s(retry_s), wait_s(retry_s) {}
    // The active level failed: one level down (never below memgov rules). Returns (from, to).
    std::pair<Level, Level> fail(double now_s, const std::string &reason);
    // The level to probe now, if a retry is due.
    std::optional<Level> probe_due(double now_s) const;
    // A probe of `to` succeeded: control moves up; further retries continue towards the top.
    std::pair<Level, Level> recover(double now_s, Level to);
    // A probe failed: wait twice as long before the next one.
    void probe_failed(double now_s, const std::string &reason);
    std::optional<double> next_probe_in(double now_s) const;
    bool holds_lease() const { return active <= Level::Solver; }
    Value to_json(double now_s) const;
};

// How many planner threads may run at once, counting the ones that missed their deadline and were
// left to finish alone. A planner that keeps hanging cannot pile up threads: once the limit is
// reached the call fails at once (and the ladder moves down) until one of them ends.
struct Limiter {
    std::atomic<size_t> in_flight{0};
    size_t max;
    explicit Limiter(size_t m) : max(m) {}
};
extern Limiter PLANNERS;

// Runs `f` on its own thread and waits at most `deadline`. An exception, an error or a missed
// deadline all come back as an error with a reason. A thread that misses its deadline is left to
// finish alone, and at most limiter.max such threads exist at once.
template <class T>
Result<T> run_limited(Limiter &limiter, std::chrono::milliseconds deadline, std::function<Result<T>()> f) {
    size_t n = limiter.in_flight.fetch_add(1);
    if (n >= limiter.max) {
        limiter.in_flight.fetch_sub(1);
        return Result<T>::err(sfmt("%zu planner threads still running after missed deadlines: not starting another", n));
    }
    struct State {
        std::mutex m;
        std::condition_variable cv;
        std::optional<Result<T>> r;
    };
    auto st = std::make_shared<State>();
    Limiter *lim = &limiter;
    try {
        std::thread([st, f, lim] {
            auto call = [&]() -> Result<T> {
                try {
                    return f();
                } catch (const std::exception &e) {
                    return Result<T>::err(std::string("planner panicked: ") + e.what());
                } catch (...) {
                    return Result<T>::err("planner panicked: unknown");
                }
            };
            Result<T> r = call();
            lim->in_flight.fetch_sub(1);  // the slot is free before the caller sees the answer
            std::lock_guard<std::mutex> g(st->m);
            st->r.emplace(std::move(r));
            st->cv.notify_all();
        }).detach();
    } catch (const std::system_error &e) {
        limiter.in_flight.fetch_sub(1);
        return Result<T>::err(std::string("cannot start the planner thread: ") + e.what());
    }
    std::unique_lock<std::mutex> g(st->m);
    if (!st->cv.wait_for(g, deadline, [&] { return st->r.has_value(); }))
        return Result<T>::err(sfmt("no answer within %lld ms", (long long)deadline.count()));
    return std::move(*st->r);
}

template <class T> Result<T> run_with_deadline(std::chrono::milliseconds deadline, std::function<Result<T>()> f) {
    return run_limited<T>(PLANNERS, deadline, std::move(f));
}

} // namespace mg
