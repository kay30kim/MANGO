// Counterbalanced scenario runs and within-round comparisons.
//
// Each round runs every mode of a scenario once, and the mode order rotates from round to round.
// `paired()` compares each reference run (baseline or rules) with the managed run of the same round
// on one metric of the recorded summary. The metric comes from the scenario's `paired` block
// (default: the share of cluster frames delivered on time, higher is better):
//   "paired": {"metric": "ota_adaptive.private_bytes", "better": "lower", "min_factor": 3}
// For every complete pair it reports the difference (managed - reference, in the metric's unit)
// and the improvement factor (reference / managed when lower is better, managed / reference when
// higher is better). An optional criterion (`min_factor` or `min_delta`) must hold in every round,
// and every attempted round must have produced a complete pair. `"also": ["metric", ...]` lists
// companion metrics (for example the time a RAM saving costs) that are reported, not judged.
#include <algorithm>
#include <cmath>
#include <map>

#include "commands.hpp"

namespace mg {
namespace experiment {

Result<std::vector<std::pair<size_t, std::string>>> schedule(const Value &sc, const std::optional<std::vector<std::string>> &requested, size_t repeats) {
    using R = Result<std::vector<std::pair<size_t, std::string>>>;
    std::vector<std::string> modes;
    if (requested) modes = *requested;
    else if (sc["modes"].is_array())
        for (auto &v : sc["modes"].items()) modes.push_back(v.str_or(""));
    else if (sc["ab"] == true) modes = {"baseline", "managed"};
    else modes = {"managed"};
    bool bad = modes.empty();
    for (size_t i = 0; i < modes.size() && !bad; i++) {
        const std::string &m = modes[i];
        bool known = m == "baseline" || m == "rules" || m == "managed" || sc["variants"].get(m);
        if (!known || std::find(modes.begin(), modes.begin() + (long)i, m) != modes.begin() + (long)i) bad = true;
    }
    if (bad) {
        std::vector<std::string> q;
        for (auto &m : modes) q.push_back(quote(m));
        return R::err("invalid or duplicate scenario modes: [" + join(q, ", ") + "]");
    }
    std::vector<std::pair<size_t, std::string>> jobs;
    for (size_t round = 1; round <= repeats; round++) {
        for (auto &m : modes) jobs.push_back({round, m});
        std::rotate(modes.begin(), modes.begin() + 1, modes.end());
    }
    return jobs;
}

namespace {

struct Spec {
    std::string metric;
    bool lower_is_better = false;
    std::optional<double> min_factor, min_delta;
};

Result<Spec> spec(const Value &v) {
    if (v.is_null()) return Spec{"cluster_on_time_percent", false, std::nullopt, std::nullopt};
    auto metric = v["metric"].as_str();
    if (!metric || metric->empty()) return Result<Spec>::err("paired block without a metric");
    Spec s{*metric, false, v["min_factor"].as_f64(), v["min_delta"].as_f64()};
    auto better = v["better"].as_str();
    if (better && *better == "lower") s.lower_is_better = true;
    else if (better && *better != "higher") return Result<Spec>::err("paired.better must be lower or higher, not " + *better);
    return s;
}

std::optional<double> median(const std::vector<double> &sorted) {
    size_t n = sorted.size();
    if (n == 0) return std::nullopt;
    return (sorted[(n - 1) / 2] + sorted[n / 2]) / 2.0;
}

Value opt(std::optional<double> x) { return x ? Value(*x) : Value(); }

} // namespace

// Failed policy expectations are still legitimate measured outcomes. Missing data never form a
// pair, and a criterion fails unless every attempted round produced a complete pair that meets it.
std::vector<Value> paired(const std::vector<Value> &results) {
    std::map<std::pair<std::string, std::string>, std::pair<Value, Array>> groups;
    // Every other mode is compared with the scenario's "against" mode (default "managed").
    auto against = [](const Value &r) { return r["paired_spec"]["against"].str_or("managed"); };
    for (auto &reference : results) {
        if (reference["mode"] == against(reference)) continue;
        std::string sname = reference["name"].str_or("?"), mode = reference["mode"].str_or("?"), target = against(reference);
        const Value *managed = nullptr;
        for (auto &r : results)
            if (r["mode"] == target && r["name"] == sname && r["round"] == reference["round"]) { managed = &r; break; }
        Value spec_value = managed && !(*managed)["paired_spec"].is_null() ? (*managed)["paired_spec"] : reference["paired_spec"];
        auto key = std::make_pair(sname, mode);
        if (!groups.count(key)) groups[key] = {spec_value, Array{}};
        auto &entry = groups[key];
        auto s = spec(spec_value);
        if (!s) {
            entry.second.push_back(obj({{"round", reference["round"]}, {"error", s.error()}}));
            continue;
        }
        const std::string &metric = s.value().metric;
        auto a = scenario::lookup(reference["summary"], metric);
        std::optional<double> b = managed ? scenario::lookup((*managed)["summary"], metric) : std::nullopt;
        std::optional<double> delta, factor;
        if (a && b) {
            delta = *b - *a;
            double num = s.value().lower_is_better ? *a : *b, den = s.value().lower_is_better ? *b : *a;
            if (den > 0.0) factor = num / den;
        }
        Array also;
        for (auto &m : spec_value["also"].items())
            if (auto ms = m.as_str())
                also.push_back(obj({{"metric", *ms}, {"reference_value", opt(scenario::lookup(reference["summary"], *ms))},
                                    {"managed_value", opt(managed ? scenario::lookup((*managed)["summary"], *ms) : std::nullopt)}}));
        entry.second.push_back(obj({{"round", reference["round"]}, {"reference_session", reference["session"]},
                                    {"managed_session", managed ? (*managed)["session"] : Value()}, {"reference_value", opt(a)},
                                    {"managed_value", opt(b)}, {"delta", opt(delta)}, {"factor", opt(factor)}, {"also", Value(also)}}));
    }
    std::vector<Value> out;
    for (auto &[key, val] : groups) {
        const Value &spec_value = val.first;
        const Array &rounds = val.second;
        auto s = spec(spec_value);
        auto collect = [&](const char *k) {
            std::vector<double> v;
            for (auto &r : rounds)
                if (auto x = r[k].as_f64()) v.push_back(*x);
            std::sort(v.begin(), v.end());
            return v;
        };
        auto deltas = collect("delta"), factors = collect("factor");
        size_t complete = 0;
        for (auto &r : rounds)
            if (r["delta"].is_number()) complete++;
        Value metric, better, criterion, pass;
        if (s) {
            bool all = complete == rounds.size() && complete > 0;
            auto f = s.value().min_factor, d = s.value().min_delta;
            if (f || d)
                pass = Value(all && (!f || (factors.size() == complete && !factors.empty() && factors.front() >= *f)) &&
                             (!d || (!deltas.empty() && deltas.front() >= *d)));
            criterion = obj({{"min_factor", opt(f)}, {"min_delta", opt(d)}});
            metric = s.value().metric;
            better = s.value().lower_is_better ? "lower" : "higher";
        } else {
            criterion = obj({{"error", s.error()}});
            pass = false;
        }
        // companion metrics: medians of each side over the complete rounds
        Array also;
        for (auto &m : spec_value["also"].items()) {
            auto ms = m.as_str();
            if (!ms) continue;
            auto side = [&](const char *k) {
                std::vector<double> v;
                for (auto &r : rounds)
                    for (auto &x : r["also"].items())
                        if (x["metric"] == *ms)
                            if (auto y = x[k].as_f64()) v.push_back(*y);
                std::sort(v.begin(), v.end());
                return median(v);
            };
            also.push_back(obj({{"metric", *ms}, {"reference_median", opt(side("reference_value"))}, {"managed_median", opt(side("managed_value"))}}));
        }
        out.push_back(obj({{"scenario", key.first}, {"reference", key.second}, {"metric", metric}, {"better", better}, {"also", Value(also)},
                           {"complete", (unsigned long long)complete}, {"attempted", (unsigned long long)rounds.size()}, {"median_delta", opt(median(deltas))},
                           {"min_delta", deltas.empty() ? Value() : Value(deltas.front())}, {"max_delta", deltas.empty() ? Value() : Value(deltas.back())},
                           {"median_factor", opt(median(factors))}, {"min_factor", factors.empty() ? Value() : Value(factors.front())},
                           {"max_factor", factors.empty() ? Value() : Value(factors.back())}, {"criterion", criterion}, {"pass", pass},
                           {"rounds", Value(rounds)}}));
    }
    return out;
}

std::string markdown(const std::vector<Value> &groups) {
    std::string s;
    auto fmt = [](const Value &v) {
        auto x = v.as_f64();
        if (!x) return std::string("-");
        return std::fabs(*x) >= 1000.0 ? sfmt("%.0f", *x) : sfmt("%.2f", *x);
    };
    for (auto &g : groups) {
        std::string metric = g["metric"].str_or("?");
        auto p = g["pass"].as_bool();
        const char *verdict = !p ? "" : *p ? " PASS" : " FAIL";
        // a factor needs a nonzero denominator (a managed value of 0 when lower is better has none)
        std::string factor = g["median_factor"].is_number() ? "Factor median " + fmt(g["median_factor"]) + "x (min " + fmt(g["min_factor"]) + "x); " : "";
        s += "\n" + g["scenario"].str_or("?") + " (managed vs " + g["reference"].str_or("?") + "): " + metric + ", " + g["better"].str_or("?") +
             " is better. " + factor + "difference median " + fmt(g["median_delta"]) + " (min " + fmt(g["min_delta"]) + ", max " + fmt(g["max_delta"]) +
             "); " + g["complete"].dump() + "/" + g["attempted"].dump() + " complete pairs." + verdict + "\n";
        for (auto &a : g["also"].items())
            s += "  also " + a["metric"].str_or("?") + ": median " + fmt(a["reference_median"]) + " (" + g["reference"].str_or("?") + ") vs " +
                 fmt(a["managed_median"]) + " (managed)\n";
    }
    return s;
}

} // namespace experiment
} // namespace mg
