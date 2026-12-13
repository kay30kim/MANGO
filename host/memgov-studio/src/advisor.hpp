// The advisor slot: the top of the fallback ladder.
//
// An advisor is any program that speaks NDJSON on stdin/stdout. Each cycle the studio writes one
// {"type":"observation", ...} line (fitted models, tiers, bounds, reserve, horizon, cost weights)
// and expects one {"type":"plan","plan":{...},"explanation":"..."} line back before a deadline.
// The plan is validated and scored by the same simulation as the solver's, and the solver's plan
// overrules it when the solver's is clearly cheaper. A late, missing or invalid answer is a failure:
// the advisor process is killed and the ladder falls back to the solver.
//
// Built in: `memgov-studio advisor-ml` (adaptive forecaster, ml_advisor.cpp), `advisor-mock` (the
// grid heuristic standing in for a model, can be told to hang, so the fallback path can be shown and
// tested end to end) and `advisor-api` (one model proposal per user request from any OpenAI-compatible endpoint, openai_advisor.cpp).
#pragma once
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "optimizer.hpp"
#include "sys.hpp"
#include "util.hpp"

namespace mg {

using Answer = std::pair<Plan, std::string>;

class Advisor {
public:
    std::string spec;
    std::vector<std::string> command;
    std::string label;
    bool hang = false;  // tell every new advisor process to hang (fault injection that survives restarts)

    // `spec` is "ml" (built-in adaptive forecaster), "mock" (grid stand-in), or a command line.
    explicit Advisor(const std::string &spec);
    static std::unique_ptr<Advisor> from_command(std::vector<std::string> command);
    ~Advisor();

    // Sends one observation and waits for the plan. On any failure the process is stopped, so the
    // next call (a probe) starts a fresh one.
    Result<Answer> ask(const Value &observation, std::chrono::milliseconds deadline);
    void stop();
    void set_hang(bool h);

private:
    Advisor() = default;
    Status spawn();
    Status send(const Value &v);
    std::unique_ptr<sys::Child> child_;
    std::unique_ptr<sys::Pipe> stdin_;
    std::shared_ptr<sys::LineQueue> rx_;
};

Result<Answer> parse_answer(const Value &v);
// The observation message an advisor receives.
Value observation_message(const Observation &obs, const std::vector<Model> &ms, const Settings &cfg);
// Checks a plan against what a planner may change; the error says why it is invalid.
Status validate(const Observation &obs, const std::vector<Model> &ms, const Plan &plan);
// The bounds an advisor message carries, as an observation without processes.
Observation observation_from_message(const Value &v);
// `memgov-studio advisor-mock`: answers each observation with the grid-search plan until told to
// hang ({"type":"fault","kind":"hang"}), after which it reads but never answers.
int run_mock();

} // namespace mg
