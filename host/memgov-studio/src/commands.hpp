// The studio's offline and batch commands, and the web UI server.
#pragma once
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"
#include "sys.hpp"
#include "util.hpp"

namespace mg {

struct Args;
struct Shared;

// Preloaded scenario battery (scenarios/battery.json, embedded in the executable): running one
// scenario on the target, judging its expectations, re-judging archived sessions.
namespace scenario {
const std::string &embedded();
Result<Value> load(const std::optional<std::string> &path);
const Value *find(const Value &battery, const std::string &name);
std::vector<std::string> all_names(const Value &battery);
double ram_scale(const Value &battery, const Value &sc, uint64_t total_bytes);
Value scale_scenario(const Value &battery, const Value &sc, double k);
Result<std::string> scaled_config_command(const Value &battery, const std::string &config, const std::string &scaled, double k);
struct ModeSpec {
    std::string base, config;
    Object vars;
    bool judged = false;
};
Result<ModeSpec> mode_spec(const Value &sc, const std::string &mode);
std::optional<double> lookup(const Value &summary, const std::string &path);
std::pair<bool, std::vector<Value>> evaluate(const Value &summary, const std::vector<Value> &expect);
Result<std::pair<bool, std::vector<Value>>> assess(const Value &sc, const std::string &mode, const Value &summary);
Result<Value> verify(const std::string &dir);
std::string workload_command(const Value &sc, const Object &vars);
Result<Value> run(const std::shared_ptr<Shared> &shared, const Args &a, const std::string &host, const Value &battery, const Value &sc,
                  const std::string &mode);
std::string markdown(const std::vector<Value> &results);
} // namespace scenario

// Counterbalanced scenario runs and within-round comparisons.
namespace experiment {
Result<std::vector<std::pair<size_t, std::string>>> schedule(const Value &sc, const std::optional<std::vector<std::string>> &requested, size_t repeats);
std::vector<Value> paired(const std::vector<Value> &results);
std::string markdown(const std::vector<Value> &groups);
} // namespace experiment

// `memgov-studio bench`: the planners side by side on preloaded synthetic cases.
namespace bench {
std::vector<Value> run();
void print(const std::vector<Value> &results);
} // namespace bench

// Minimum viable RAM from a capacity sweep.
namespace capacity {
Result<std::vector<Value>> collect(const std::vector<std::string> &dirs, const std::string &scenario);
Value analyze(const std::vector<Value> &runs, const std::string &reference, const std::string &target);
std::string markdown(const Value &a);
int command(const std::vector<std::string> &raw);
} // namespace capacity

// `memgov-studio sdv-report`: the delivery-van cockpit experiment.
namespace sdv {
int command(const std::vector<std::string> &raw);
Result<Value> analyse(const sys::fs::path &dir);
// A raw DEFLATE stream (RFC 1951) and the CRC-32 of gzip and ZIP.
bool inflate_raw(const std::string &deflated, std::string &out);
uint32_t crc32_bytes(const std::string &bytes);
} // namespace sdv

// `memgov-studio verify-evidence <campaign.zip|dir>`: replays an archived multi-application benchmark
// campaign (docs/evidence/multi-benchmark) and reproduces its report.json exactly.
namespace evidence {
int command(const std::vector<std::string> &raw);
Result<std::string> verify(const sys::fs::path &campaign);
// Python's statistics.mean (exact, rounded once) and builtins.sum (Neumaier) on doubles.
double python_mean(const std::vector<double> &values);
double python_sum(const std::vector<double> &values);
} // namespace evidence

// `memgov-studio advisor-api` (alias advisor-openai): one model proposal per request from any
// OpenAI-compatible endpoint (Responses or Chat Completions), on the advisor protocol (stdin/stdout),
// with a strict candidate contract and optional evidence recording.
namespace openai {
int command(const std::vector<std::string> &raw);
// The same on any streams (raw[0] and raw[1] are the program and the command name).
int run(const std::vector<std::string> &raw, std::istream &in, std::ostream &out);
std::string sha256_hex(const std::string &bytes);
// The strict contract on a Studio request (observation + solver_plan + solver_cost).
Status check_request(const Value &message);
} // namespace openai

// Minimal HTTP/1.1 server for the local web UI.
namespace http {
std::unique_ptr<sys::Listener> bind(const std::string &addr, std::string *error);
void serve(std::shared_ptr<sys::Listener> listener, std::shared_ptr<Shared> shared);
bool same_origin(const std::string &head);
Result<std::string> advisor_action(const std::string &head, const std::string &body);
} // namespace http

} // namespace mg
