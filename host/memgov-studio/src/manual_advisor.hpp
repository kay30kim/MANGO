// External advisors (an AI model behind `--advisor-command`) receive one observation per explicit
// user request ("Ask AI"). Solver planning and lease renewal continue while a separate worker waits
// for the answer; the answer is then rechecked against fresh QNX state and the solver, sent as one
// atomic `live-plan` command, confirmed by a target readback, and rolled back if the applications'
// health reports regress.
#pragma once
#include <map>
#include <optional>
#include <string>

#include "advisor.hpp"
#include "optimizer.hpp"
#include "sys.hpp"
#include "util.hpp"

namespace mg {

struct Shared;

struct ManualAdvisor {
    struct Answer {
        uint64_t generation;
        Result<std::pair<Plan, std::string>> result;
        Value identity;
        sys::Clock::time_point started;
        double elapsed_ms;
    };
    struct Sent {
        uint64_t request_id;
        Value identity;
        Plan plan;
        sys::Clock::time_point at;
        bool acknowledged = false, matched = false;
        uint64_t sample_ns = 0;
    };
    struct Health {
        uint64_t requests, failures, p99_us, rps_milli, count;
        sys::Clock::time_point at;
    };
    struct Trial {
        Value identity;
        uint64_t reserve;
        std::map<int64_t, Health> health;
        std::map<int64_t, uint32_t> bad_windows;
    };

    bool pending = false, busy = false;
    uint64_t generation = 0, requests = 0;
    std::string status_, detail;
    std::optional<Answer> answer;
    std::optional<std::pair<uint64_t, Value>> validated;
    std::optional<Sent> sent;
    std::map<int64_t, Health> health;
    std::optional<Value> sample;
    std::optional<Trial> trial;
    std::optional<std::string> rollback_reason;

    Value to_json(bool configured) const;
    void status(const std::string &state, const std::string &detail);
    void expire_readback();
    bool healthy(const Value &sample) const;
};

namespace manual {
Result<Value> identity(const Value &sample, bool ownership);
Status request(Shared &shared);
void cancel(Shared &shared);
// Caller holds planning_action, ordering this release after any in-flight apply.
void withdraw(Shared &shared);
bool improves(double candidate, double solver);
bool service_preserved(const SimResult &candidate, const SimResult &baseline);
void cycle(Shared &shared, const Observation &obs, const Value &sample, Outcome &baseline);
Result<std::string> command(const Value &sample, const Plan &plan, uint64_t reserve, uint64_t request_id);
std::string apply(Shared &shared, const Observation &obs, const Outcome &out, bool dry);
void observe(Shared &shared, const Value &record);
// Called by the independent heartbeat even while the solver or the AI request is busy.
void monitor(Shared &shared);
} // namespace manual

} // namespace mg
