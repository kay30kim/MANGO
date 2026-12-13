// Minimum viable RAM. Reads the battery results of a capacity sweep (tools\experiments\ram-sweep.ps1: one
// directory per guest RAM size, each with a vm.json saying the configured size and what QNX
// reported) and finds, per strategy, the lowest tested RAM at which every run met the scenario's
// service contract. A run that ended in an infrastructure error is kept and shown, and makes its
// capacity unproven for that strategy (it is neither a pass nor a policy failure).
//
//   saving % = 100 x (B_reference,min - B_target,min) / B_reference,min
#include <algorithm>
#include <cmath>
#include <iostream>

#include "commands.hpp"

namespace mg {
namespace capacity {

namespace fs = sys::fs;

static void find(const fs::path &dir, const std::string &name, std::vector<fs::path> &out) {
    std::error_code ec;
    std::vector<fs::path> entries;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) entries.push_back(it->path());
    std::sort(entries.begin(), entries.end());
    for (auto &p : entries) {
        if (fs::is_directory(p, ec)) find(p, name, out);
        else if (p.filename() == name) out.push_back(p);
    }
}

// The capacity a battery result belongs to: the nearest vm.json above it.
static std::optional<Value> vm_info(const fs::path &path) {
    for (fs::path d = path.parent_path(); !d.empty(); d = d.parent_path()) {
        std::string t;
        if (sys::read_file(d / "vm.json", t)) return Value::parse(t);
        if (d == d.parent_path()) break;
    }
    return std::nullopt;
}

Result<std::vector<Value>> collect(const std::vector<std::string> &dirs, const std::string &scenario) {
    using R = Result<std::vector<Value>>;
    std::vector<fs::path> files;
    for (auto &d : dirs) find(fs::u8path(d), "battery.json", files);
    std::vector<Value> runs;
    for (auto &f : files) {
        std::string text, e;
        if (!sys::read_file(f, text)) return R::err(sys::path_str(f) + ": cannot read");
        auto rows = Value::parse(text, &e);
        if (!rows) return R::err(sys::path_str(f) + ": " + e);
        auto vm = vm_info(f);
        for (auto &r : rows->items()) {
            if (r["name"] != scenario) continue;
            std::optional<uint64_t> configured = vm ? (*vm)["configured_mib"].as_u64() : std::nullopt;
            auto reported = r["total_bytes"].as_u64();
            if (!reported && vm) reported = (*vm)["qnx_total_bytes"].as_u64();
            std::optional<uint64_t> cap = configured;
            if (!cap && reported) cap = (uint64_t)std::round((double)*reported / 1048576.0);
            if (!cap) return R::err(sys::path_str(f) + ": a run without a known RAM size (no vm.json and no total_bytes)");
            Array failed;
            for (auto &c : r["results"].items())
                if (c["pass"] != true) failed.push_back(c["metric"]);
            runs.push_back(obj({{"capacity_mib", (unsigned long long)*cap}, {"qnx_total_bytes", reported ? Value((unsigned long long)*reported) : Value()},
                                {"mode", r["mode"]}, {"round", r["round"]}, {"pass", r["pass"] == true},
                                {"error", r.get("error") ? *r.get("error") : Value()}, {"failed_checks", Value(failed)}, {"session", r["session"]},
                                {"file", sys::path_str(f)}}));
        }
    }
    return runs;
}

Value analyze(const std::vector<Value> &runs, const std::string &reference, const std::string &target) {
    std::vector<uint64_t> caps;
    for (auto &r : runs)
        if (auto c = r["capacity_mib"].as_u64()) caps.push_back(*c);
    std::sort(caps.begin(), caps.end(), std::greater<uint64_t>());
    caps.erase(std::unique(caps.begin(), caps.end()), caps.end());
    std::vector<std::string> modes;
    for (auto &r : runs) {
        std::string m = r["mode"].str_or("?");
        if (std::find(modes.begin(), modes.end(), m) == modes.end()) modes.push_back(m);
    }
    Object cells, minima;
    for (auto &m : modes) {
        Object row;
        std::optional<uint64_t> lowest;
        bool monotonic = true, failed_above = false;
        for (uint64_t c : caps) {
            std::vector<const Value *> these;
            for (auto &r : runs)
                if (r["mode"] == m && r["capacity_mib"] == c) these.push_back(&r);
            if (these.empty()) continue;
            size_t errors = 0, passes = 0;
            for (auto r : these) {
                if (!(*r)["error"].is_null()) errors++;
                if ((*r)["pass"] == true) passes++;
            }
            bool proven = errors == 0 && passes == these.size();
            if (proven) {
                if (failed_above) monotonic = false;
                lowest = lowest ? std::min(*lowest, c) : c;
            } else if (errors == 0) failed_above = true;
            std::vector<std::string> failed;
            for (auto r : these)
                for (auto &x : (*r)["failed_checks"].items())
                    if (auto s = x.as_str()) failed.push_back(*s);
            std::sort(failed.begin(), failed.end());
            failed.erase(std::unique(failed.begin(), failed.end()), failed.end());
            Array fa(failed.begin(), failed.end());
            row[std::to_string(c)] = obj({{"runs", (unsigned long long)these.size()}, {"passes", (unsigned long long)passes},
                                          {"errors", (unsigned long long)errors}, {"proven", proven}, {"failed_checks", Value(fa)}});
        }
        cells[m] = Value(row);
        minima[m] = obj({{"lowest_proven_mib", lowest ? Value((unsigned long long)*lowest) : Value()}, {"monotonic", monotonic}});
    }
    auto lo = [&](const std::string &m) -> std::optional<uint64_t> {
        auto it = minima.find(m);
        return it == minima.end() ? std::nullopt : it->second["lowest_proven_mib"].as_u64();
    };
    Value saving;
    if (auto r = lo(reference), t = lo(target); r && t) saving = Value(100.0 * ((double)*r - (double)*t) / (double)*r);
    Array ca, ma;
    for (auto c : caps) ca.push_back((unsigned long long)c);
    for (auto &m : modes) ma.push_back(m);
    return obj({{"capacities_mib", Value(ca)}, {"modes", Value(ma)}, {"cells", Value(cells)}, {"minima", Value(minima)}, {"reference", reference},
                {"target", target}, {"saving_percent", saving}, {"runs", (unsigned long long)runs.size()}});
}

std::string markdown(const Value &a) {
    std::vector<std::string> modes;
    for (auto &m : a["modes"].items())
        if (auto s = m.as_str()) modes.push_back(*s);
    std::string dashes;
    for (size_t i = 0; i < modes.size(); i++) dashes += "---|";
    std::string s = "| Guest RAM | " + join(modes, " | ") + " |\n|---|" + dashes + "\n";
    for (auto &cv : a["capacities_mib"].items()) {
        auto c = cv.as_u64();
        if (!c) continue;
        std::vector<std::string> cells;
        for (auto &m : modes) {
            const Value &x = a["cells"][m][std::to_string(*c)];
            if (x.is_null()) {
                cells.push_back("not run");
                continue;
            }
            std::string t = std::string(x["proven"] == true ? "PASS" : "FAIL") + " " + x["passes"].dump() + "/" + x["runs"].dump();
            if (x["errors"].u64_or(0) > 0) t += ", " + x["errors"].dump() + " error(s)";
            std::vector<std::string> failed;
            for (auto &f : x["failed_checks"].items())
                if (auto fs_ = f.as_str()) failed.push_back(*fs_);
            if (!failed.empty()) t += " (" + join(failed, ", ") + ")";
            cells.push_back(t);
        }
        s += "| " + std::to_string(*c) + " MiB | " + join(cells, " | ") + " |\n";
    }
    s += "\nLowest guest RAM at which every run met the contract:\n\n";
    for (auto &m : modes) {
        const Value &v = a["minima"][m];
        auto n = v["lowest_proven_mib"].as_u64();
        s += "- " + m + ": " + (n ? std::to_string(*n) + " MiB" : "none of the tested sizes") +
             (v["monotonic"] == false ? " (not monotonic: a larger size failed)" : "") + "\n";
    }
    if (auto p = a["saving_percent"].as_f64())
        s += sfmt("\nRAM saving, %s vs %s: %.1f%% less guest RAM for the same contract.\n", a["target"].str_or("").c_str(), a["reference"].str_or("").c_str(), *p);
    return s;
}

int command(const std::vector<std::string> &raw) {
    std::vector<std::string> dirs;
    std::string scenario = "ram-contract", reference = "static", target = "adaptive";
    bool as_json = false;
    for (size_t i = 2; i < raw.size(); i++) {
        auto next = [&]() { return ++i < raw.size() ? raw[i] : std::string(); };
        if (raw[i] == "--scenario") scenario = next();
        else if (raw[i] == "--reference") reference = next();
        else if (raw[i] == "--target") target = next();
        else if (raw[i] == "--json") as_json = true;
        else dirs.push_back(raw[i]);
    }
    if (dirs.empty()) {
        std::cerr << "usage: memgov-studio capacity <sweep-dir>... [--scenario ram-contract] [--reference static] [--target adaptive] [--json]\n";
        return 2;
    }
    auto runs = collect(dirs, scenario);
    if (!runs) {
        std::cerr << "memgov-studio: " << runs.error() << "\n";
        return 1;
    }
    if (runs.value().empty()) {
        std::cerr << "memgov-studio: no " << scenario << " runs found\n";
        return 1;
    }
    Value a = analyze(runs.value(), reference, target);
    std::string md = markdown(a);
    sys::write_file(fs::u8path(dirs[0]) / "capacity.md", md);
    sys::write_file(fs::u8path(dirs[0]) / "capacity.json", a.pretty());
    if (as_json) std::cout << a.pretty() << "\n";
    else std::cout << md;
    return 0;
}

} // namespace capacity
} // namespace mg
