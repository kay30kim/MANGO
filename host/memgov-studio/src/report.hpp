// `memgov-studio report <session>...`: compares recorded sessions (for example baseline vs managed)
// with exact numbers taken from the recorded stream, the workloads' own terminal lines and the OTA
// verifier logs.
#pragma once
#include <string>
#include <vector>

#include "json.hpp"
#include "util.hpp"

namespace mg {

// Summary of one session as JSON (exact integers wherever the source is exact).
Result<Value> summarize(const std::string &dir);
bool print_report(const std::vector<std::string> &dirs, bool as_json);

// The last path component, as Rust's Path::file_name (trailing separators ignored).
std::string base_name(const std::string &path);

namespace detail {
// nearest-rank percentile of a sorted list
std::optional<uint64_t> pct(const std::vector<uint64_t> &sorted, double p);
Result<Value> terminal_counters(const std::string &log, const Value &streamed);
// The last {"service":...} line of every workload log in the session, keyed by service name.
Result<Object> read_services(const std::string &dir);
// Per-service maps for the scenario expectations, plus the admission/reclaim protocol ledger.
Result<Object> elastic_summary(const std::string &dir, const std::vector<Value> &recs);
Result<Value> ota_arm(const Value &log, const std::string &strategy, const std::vector<const Value *> &samples);
Result<Value> ota_compare(const Value &whole, const Value &stream, const std::vector<const Value *> &samples);
} // namespace detail

} // namespace mg
