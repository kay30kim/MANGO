#include "control.hpp"

#include <algorithm>
#include <cmath>

namespace mg {

Limiter PLANNERS(2);

const char *level_name(Level l) {
    switch (l) {
    case Level::Advisor: return "advisor";
    case Level::Solver: return "solver";
    case Level::Rules: return "rules";
    default: return "plain";
    }
}

const char *level_label(Level l) {
    switch (l) {
    case Level::Advisor: return "AI advisor";
    case Level::Solver: return "Solver (MILP)";
    case Level::Rules: return "memgov rules";
    default: return "plain QNX";
    }
}

static Level below(Level l) { return l == Level::Advisor ? Level::Solver : Level::Rules; }
static Level above(Level l) { return (l == Level::Rules || l == Level::Plain) ? Level::Solver : Level::Advisor; }

std::pair<Level, Level> Ladder::fail(double now_s, const std::string &reason) {
    Level from = active;
    active = below(from);
    last_reason = reason;
    wait_s = retry_s;
    retry_at = now_s + wait_s;
    return {from, active};
}

std::optional<Level> Ladder::probe_due(double now_s) const {
    if (retry_at && now_s >= *retry_at && active > top) return std::max(above(active), top);
    return std::nullopt;
}

std::pair<Level, Level> Ladder::recover(double now_s, Level to) {
    Level from = active;
    active = to;
    wait_s = retry_s;
    if (to > top) retry_at = now_s + retry_s;
    else retry_at.reset();
    return {from, to};
}

void Ladder::probe_failed(double now_s, const std::string &reason) {
    wait_s = std::min(wait_s * 2.0, 8.0 * retry_s);
    retry_at = now_s + wait_s;
    last_reason = reason;
}

std::optional<double> Ladder::next_probe_in(double now_s) const {
    if (!retry_at) return std::nullopt;
    return std::max(*retry_at - now_s, 0.0);
}

Value Ladder::to_json(double now_s) const {
    auto next = next_probe_in(now_s);
    return obj({{"active", level_name(active)}, {"label", level_label(active)}, {"top", level_name(top)},
                {"next_probe_s", next ? Value(std::round(*next * 10.0) / 10.0) : Value()}, {"last_reason", last_reason}});
}

} // namespace mg
