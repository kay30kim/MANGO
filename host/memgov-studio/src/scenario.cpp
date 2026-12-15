// Preloaded scenario battery (scenarios/battery.json, embedded in the executable).
//
// Running one scenario on the target: stop leftovers, start memgov under memgov-guard with the
// scenario's config (dry-run for a baseline), wait for the live link to see the new memgov, record a
// session, start the workloads as qnxuser (each with its own start delay), inject the listed faults
// on time, stop everything, copy the workload logs into the session and check the expectations
// against the recorded numbers (summarize). The result goes into scenario.json in the session and
// into the live view.
//
// RAM scaling: battery sizes are written for ram_scaling.reference_mib (1 GiB). On a target with
// more RAM, a scenario marked scale_with_ram runs with its size arguments, the listed memgov config
// keys and its expectations marked "scale" multiplied by total RAM / reference, so every load is the
// same share of RAM as on the reference VM. The factor is recorded with the session.
#include <algorithm>
#include <cmath>
#include <iostream>
#include <thread>

#include "commands.hpp"
#include "report.hpp"
#include "solver.hpp"
#include "studio.hpp"

extern const unsigned char studio_battery_data[];
extern const unsigned long studio_battery_size;

namespace mg {
namespace scenario {

using sys::Clock;
static const char *ROOT_DIR = "/data/home/root/memgov";
static const char *DEMO_DIR = "memgov-demo";  // in qnxuser's home
static const double TIMEOUT_S = 40.0;

const std::string &embedded() {
    static const std::string text((const char *)studio_battery_data, studio_battery_size);
    return text;
}

Result<Value> load(const std::optional<std::string> &path) {
    std::string text;
    if (path) {
        if (!sys::read_file(sys::fs::u8path(*path), text)) return Result<Value>::err("cannot read " + *path);
    } else text = embedded();
    std::string e;
    auto v = Value::parse(text, &e);
    if (!v) return Result<Value>::err("bad battery file: " + e);
    if (!(*v)["scenarios"].is_array()) return Result<Value>::err("battery file has no scenarios");
    return *v;
}

const Value *find(const Value &battery, const std::string &name) {
    for (auto &s : battery["scenarios"].items())
        if (s["name"] == name) return &s;
    return nullptr;
}

std::vector<std::string> all_names(const Value &battery) {
    std::vector<std::string> v;
    for (auto &s : battery["scenarios"].items())
        if (s["demo_only"] != true) for (auto &w : s["workloads"].items())
            if (auto n = w["name"].as_str()) v.push_back(*n);
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

double ram_scale(const Value &battery, const Value &sc, uint64_t total_bytes) {
    if (sc["scale_with_ram"] != true) return 1.0;
    auto r = battery["ram_scaling"]["reference_mib"].as_f64();
    double reference = (r && *r > 0.0 ? *r : 1024.0) * MIB;
    // Some scenarios keep part of the footprint fixed (OS and selected apps).
    // Scale the remaining working sets against the same RAM budget in both legs.
    double reserve = sc["scale_reserve_mib"].f64_or(0.0) * MIB;
    if (reserve < 0 || reserve >= reference) reserve = 0;
    double k = std::floor(((double)total_bytes - reserve) / (reference - reserve) * 100.0) / 100.0;
    return k > 1.0 ? k : 1.0;
}

Value scale_scenario(const Value &battery, const Value &sc_in, double k) {
    Value sc = sc_in;
    if (k == 1.0) return sc;
    std::vector<std::string> flags;
    for (auto &f : battery["ram_scaling"]["args"].items())
        if (auto s = f.as_str()) flags.push_back(*s);
    if (Array *ws = sc["workloads"].as_array_mut())
        for (auto &w : *ws) {
            if (w.get("scale") && w["scale"] == false) continue;
            if (Array *args = w["args"].as_array_mut())
                for (size_t i = 1; i < args->size(); i++) {
                    auto f = (*args)[i - 1].as_str();
                    bool is_size = f && std::find(flags.begin(), flags.end(), *f) != flags.end();
                    auto s = (*args)[i].as_str();
                    std::optional<double> n = s ? parse_f64(*s) : std::nullopt;
                    if (is_size && n) (*args)[i] = Value(sfmt("%.0f", std::round(*n * k)));
                }
        }
    if (Array *es = sc["expect"].as_array_mut())
        for (auto &e : *es)
            if (e["scale"] == true)
                if (auto v = e["value"].as_f64()) e["value"] = Value((unsigned long long)std::max(std::round(*v * k), 0.0));
    sc["ram_scale"] = Value(k);
    return sc;
}

static bool shell_safe(const std::string &s) {
    if (s.empty()) return false;
    for (unsigned char c : s)
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-' || c == '/') || c >= 0x80) return false;
    return true;
}

Result<std::string> scaled_config_command(const Value &battery, const std::string &config, const std::string &scaled, double k) {
    std::string prog, end;
    size_t i = 0;
    std::string ks = fmt_display(k);
    if (const Object *o = battery["ram_scaling"]["config"].as_object())
        for (auto &[key, dv] : *o) {
            auto d = dv.as_f64();
            if (!d || !std::isfinite(*d) || *d <= 0.0 || !shell_safe(key)) return Result<std::string>::err("invalid ram_scaling.config entry " + key);
            prog += sfmt("$1==\"%s\" { printf \"%%s=%%.0f\\n\", $1, $2*%s; s%zu=1; next } ", key.c_str(), ks.c_str(), i);
            end += sfmt("if (!s%zu) printf \"%s=%%.0f\\n\", %s*%s; ", i, key.c_str(), fmt_display(*d).c_str(), ks.c_str());
            i++;
        }
    return std::string("cd ") + ROOT_DIR + " && awk -F= '" + prog + "{ print } END { " + end + "}' " + config + " > " + scaled + " && cat " + scaled;
}

// Total RAM of the target in bytes (/proc/vm/stats page_count times the page size).
static Result<uint64_t> target_ram(const Args &a, const std::string &host) {
    auto out = ssh_run(a, "root", host, "grep page_count= /proc/vm/stats; getconf PAGESIZE 2>/dev/null || echo 4096", TIMEOUT_S);
    if (!out) return Result<uint64_t>::err(out.error());
    std::vector<std::string> lines;
    for (auto &l : split(out.value(), '\n'))
        if (!trim(l).empty()) lines.push_back(trim(l));
    std::optional<uint64_t> pages, page;
    if (lines.size() > 0 && starts_with(lines[0], "page_count=")) {
        auto toks = split_ws(lines[0].substr(11));
        if (!toks.empty()) {
            if (starts_with(toks[0], "0x")) {
                char *e = nullptr;
                std::string h = toks[0].substr(2);
                unsigned long long v = strtoull(h.c_str(), &e, 16);
                if (!h.empty() && e && *e == '\0') pages = v;
            } else pages = parse_u64(toks[0]);
        }
    }
    if (lines.size() > 1) {
        page = parse_u64(lines[1]);
        if (page && *page == 0) page.reset();
    }
    if (pages && page && *pages > 0) return *pages * *page;
    return Result<uint64_t>::err("cannot read the target's RAM size: " + out.value());
}

Result<ModeSpec> mode_spec(const Value &sc, const std::string &mode) {
    using R = Result<ModeSpec>;
    std::string default_config = sc["config"].str_or("memgov-battery.conf");
    ModeSpec m;
    const Value *v = sc["variants"].get(mode);
    if (v) {
        auto base = (*v)["as"].as_str();
        if (!base) return R::err("scenario variant " + mode + " names no base mode (\"as\")");
        m.base = *base;
        if (auto o = (*v)["vars"].as_object()) m.vars = *o;
        m.config = (*v)["config"].str_or(default_config);
        auto j = (*v)["judged"].as_bool();
        m.judged = j ? *j : m.base == "managed";
    } else {
        m.base = mode;
        m.config = default_config;
        m.judged = mode == "managed";
    }
    if (m.base != "baseline" && m.base != "rules" && m.base != "managed") return R::err("unknown scenario mode: " + mode);
    if (!shell_safe(m.config)) return R::err("invalid memgov config name for " + mode + ": " + m.config);
    for (auto &[k, val] : m.vars)
        if (!shell_safe(k) || !val.as_str() || !shell_safe(*val.as_str())) return R::err("invalid workload variable " + k + " for " + mode);
    if (auto cycle = sc["cycle_seconds"].as_u64()) {
        auto sec = sc["seconds"].as_f64();
        if (!*cycle || !sec || !std::isfinite(*sec) || *sec <= 0 ||
            std::fmod(*sec, (double)*cycle) != 0 || *sec / *cycle > sc["max_cycles"].u64_or(40))
            return R::err("duration must be a positive whole number of cockpit cycles");
        m.vars["cycles"] = Value(std::to_string((uint64_t)(*sec / *cycle)));
    }
    for (auto &workload : sc["workloads"].items())
        for (auto &arg : workload["args"].items()) {
            auto text = arg.str_or("");
            text = replace_all(text, "{seconds}", "60");
            for (auto &[k, val] : m.vars)
                text = replace_all(text, "{" + k + "}", val.str_or(""));
            if (text.find('{') != std::string::npos || text.find('}') != std::string::npos)
                return R::err("scenario " + sc["name"].str_or("?") + ": mode " + mode +
                              " leaves workload variable unresolved in " + arg.str_or(""));
        }
    return m;
}

// Only cap event histograms are sparse. A missing measurement is unknown.
std::optional<double> lookup(const Value &summary, const std::string &path) {
    size_t dot = path.find('.');
    if (dot == std::string::npos) {
        const Value *v = summary.get(path);
        return v ? v->as_f64() : std::nullopt;
    }
    std::string map = path.substr(0, dot), key = path.substr(dot + 1);
    const Value *m = summary.get(map);
    if (!m || !m->as_object()) return std::nullopt;
    if (const Value *v = m->get(key)) return v->as_f64();
    if (map == "caps_by_class" || map == "caps_by_source") return 0.0;
    if (map == "caps_by_process") {
        const Value *pp = summary["peak_private"].get(key);
        if (pp && pp->is_number()) return 0.0;
    }
    return std::nullopt;
}

std::pair<bool, std::vector<Value>> evaluate(const Value &summary, const std::vector<Value> &expect) {
    bool all = !expect.empty();
    std::vector<Value> rows;
    for (auto &e : expect) {
        std::string metric = e["metric"].str_or("");
        auto want = e["value"].as_f64();
        std::string op = e.get("op") ? e["op"].str_or("") : "==";
        auto actual = lookup(summary, metric);
        bool pass = false;
        if (actual && want) {
            double a = *actual, w = *want;
            if (op == "==") pass = std::fabs(a - w) < 1e-9;
            else if (op == ">=") pass = a >= w;
            else if (op == "<=") pass = a <= w;
            else if (op == ">") pass = a > w;
            else if (op == "<") pass = a < w;
        }
        all = all && pass;
        rows.push_back(obj({{"metric", metric}, {"op", op}, {"value", Value(want)}, {"actual", Value(actual)}, {"pass", pass}, {"why", e["why"]}}));
    }
    return {all, rows};
}

Result<std::pair<bool, std::vector<Value>>> assess(const Value &sc, const std::string &mode, const Value &summary) {
    using R = Result<std::pair<bool, std::vector<Value>>>;
    auto spec = mode_spec(sc, mode);
    if (!spec) return R::err(spec.error());
    auto sec = sc["seconds"].as_f64();
    if (!sec || !std::isfinite(*sec) || *sec <= 0.0) return R::err("invalid scenario duration");
    double seconds = *sec;
    if (summary["samples"].u64_or(0) < 2 || summary["duration_ns"].f64_or(0.0) < seconds * 1e9)
        return R::err("system samples do not span the requested " + fmt_display(seconds) + " seconds");
    if (summary["observed_dry_run"].as_bool() != std::optional<bool>(spec.value().base == "baseline"))
        return R::err("recorded enforcement does not match " + mode + " mode");
    const Array *workloads = sc["workloads"].as_array();
    if (!workloads || workloads->empty()) return R::err("missing workloads");
    for (auto &w : *workloads) {
        auto name = w["name"].as_str();
        if (!name) return R::err("workload without a name");
        if (*name == "soc-carveout" && sc["cycle_seconds"].is_u64()) {
            // The lab instrument is intentionally unmanaged. Validate its own
            // terminal allocation counters and duration, not managed telemetry.
            uint64_t base = 0, chunk = 0;
            const auto &args = w["args"].items();
            for (size_t i = 0; i + 1 < args.size(); ++i) {
                if (args[i] == "--base-mib") base = parse_u64(args[i + 1].str_or("")).value_or(0);
                if (args[i] == "--chunk-mib") chunk = parse_u64(args[i + 1].str_or("")).value_or(0);
            }
            const Value &c = summary["sdv"]["carveout"];
            uint64_t held = c["min_held_bytes"].u64_or(0);
            if (!base || !chunk || base > 65536 || chunk > base ||
                c["source"] != "soc-carveout.log" || c["target_bytes"].u64_or(0) != base * MIB ||
                held < (base - chunk) * MIB || c["max_held_bytes"].u64_or(UINT64_MAX) > (base + chunk) * MIB ||
                c["span_ns"].f64_or(0) < std::max(seconds - 10.0, 0.0) * 1e9)
                return R::err("unmanaged RAM carve-out did not demonstrate the configured footprint and duration");
            continue;
        }
        if (!summary["peak_private"].get(*name)) return R::err("workload " + *name + " was never observed");
        if (*name == "cluster" && summary["cluster_counter_source"] != "cluster.log") return R::err("missing terminal cluster.log for scenario");
        if (*name == "cluster") {
            double available = std::max(seconds - w["start_s"].f64_or(0.0), 0.0);
            const Array *args = w["args"].as_array();
            std::optional<double> requested;
            if (args)
                for (size_t i = 0; i + 1 < args->size(); i++)
                    if ((*args)[i] == "--seconds") {
                        if (auto s = (*args)[i + 1].as_str()) requested = parse_f64(*s);
                        break;
                    }
            double req = requested && *requested > 0.0 ? *requested : seconds;
            // Two partial one-second reporting intervals and one interval of scheduling jitter.
            double expected_span = std::max(std::min(available, req) - 3.0, 0.0);
            if (summary["cluster_report_span_ns"].f64_or(0.0) < expected_span * 1e9)
                return R::err("cluster reports ended before the requested workload duration");
        }
    }
    if (auto cycle = sc["cycle_seconds"].as_u64()) {
        uint64_t expected = (uint64_t)(seconds / *cycle);
        const auto &d = summary["sdv"];
        if (d["camera_events"].u64_or(0) != expected || d["fleet_stops"].u64_or(0) != expected ||
            d["assistant_questions"].u64_or(0) != 2 * expected || !d["nav_replans"].u64_or(0) ||
            d["ota_segments"].u64_or(0) != expected)
            return R::err("incomplete SDV service-event coverage (camera, fleet, assistant or navigation)");
    }
    if (!spec.value().judged) return std::make_pair(true, std::vector<Value>{});
    const Array *expect = sc["expect"].as_array();
    if (!expect || expect->empty()) return R::err("missing expectations for a judged mode");
    bool pressure = false;
    for (auto &e : *expect)
        if (e["metric"] == "time_critical_ns" || e["metric"] == "time_low_ns") pressure = true;
    if (pressure && summary["time_unobserved_ns"].as_u64() != std::optional<uint64_t>(0))
        return R::err("pressure duration needs a known sampling interval and continuous system samples");
    return evaluate(summary, std::vector<Value>(expect->begin(), expect->end()));
}

Result<Value> verify(const std::string &dir) {
    std::string text, e;
    sys::fs::path meta_path = sys::fs::u8path(dir) / "meta.json";
    if (!sys::read_file(meta_path, text)) return Result<Value>::err("cannot read " + sys::path_str(meta_path));
    auto meta = Value::parse(text, &e);
    if (!meta) return Result<Value>::err("invalid meta.json: " + e);
    const Value &sc = (*meta)["scenario"];
    auto mode = (*meta)["scenario_mode"].as_str();
    if (!mode) return Result<Value>::err("missing scenario_mode");
    auto summary = summarize(dir);
    if (!summary) return Result<Value>::err(summary.error());
    auto r = assess(sc, *mode, summary.value());
    if (!r) return Result<Value>::err(r.error());
    Array rows(r.value().second.begin(), r.value().second.end());
    return obj({{"session", dir}, {"name", sc["name"]}, {"mode", *mode}, {"pass", r.value().first}, {"results", Value(rows)}, {"ram_scale", sc["ram_scale"]}});
}

static void note(Shared &shared, const char *state, const Value &extra) {
    Value v = obj({{"type", "scenario"}, {"t_ns", (unsigned long long)shared.t_ns()}, {"state", state}});
    if (const Object *e = extra.as_object())
        for (auto &[k, x] : *e) v[k] = x;
    shared.host_record(v);
}

std::string workload_command(const Value &sc, const Object &vars) {
    std::string seconds = sfmt("%.0f", sc["seconds"].f64_or(60.0));
    auto fill = [&](std::string a) {
        a = replace_all(a, "{seconds}", seconds);
        for (auto &[k, v] : vars) a = replace_all(a, "{" + k + "}", v.str_or(""));
        return a;
    };
    std::string cmd = std::string("cd ") + DEMO_DIR + " || exit 1; ";
    for (auto &w : sc["workloads"].items()) {
        std::string name = w["name"].str_or("");
        std::vector<std::string> args;
        for (auto &x : w["args"].items())
            if (auto s = x.as_str()) args.push_back(fill(*s));
        std::string start = fmt_display(w["start_s"].f64_or(0.0));
        // each workload detached from the ssh session, logging to /tmp
        cmd += "(nohup sh -c 'sleep " + start + "; exec ./" + name + " " + join(args, " ") + "' > /tmp/memgov-sc-" + name + ".log 2>&1 < /dev/null &); ";
    }
    return cmd + "echo started";
}

static std::string stop_command(const std::vector<std::string> &names) {
    return "for p in memgov-guard memgov " + join(names, " ") +
           "; do slay -s TERM $p >/dev/null 2>&1; done; sleep 1; i=0; while [ $i -lt 15 ] && pidin -F %N | grep -qE '^(" + join(names, "|") +
           ")[[:space:]]*$'; do sleep 1; i=$((i+1)); done; rm -f /dev/shmem/memgov.state; grep pages_free /proc/vm/stats";
}

Result<Value> run(const std::shared_ptr<Shared> &shared, const Args &a, const std::string &host, const Value &battery, const Value &sc_in,
                  const std::string &mode) {
    using R = Result<Value>;
    auto name_p = sc_in["name"].as_str();
    if (!name_p) return R::err("scenario without a name");
    std::string name = *name_p;
    Value scv = sc_in;
    if (a.cmd == "battery" && a.seconds) scv["seconds"] = Value(*a.seconds);
    const Value &sc0 = scv;
    double seconds = sc0["seconds"].f64_or(60.0);
    auto spec_r = mode_spec(sc0, mode);
    if (!spec_r) return R::err(spec_r.error());
    ModeSpec spec = spec_r.value();
    const bool isolated = sc0["demo_only"] == true;
    const bool interactive = a.cmd == "live";
    if (isolated || interactive) {
        auto idle = ssh_run(a, "root", host,
            "if test ! -e /dev/memgov && test ! -e /dev/name/local/memgov-run; then echo COCKPIT_IDLE; else echo BUSY; fi", TIMEOUT_S);
        if (!idle) return R::err("Cannot verify idle QNX target: " + idle.error());
        if (!contains(idle.value(), "COCKPIT_IDLE"))
            return R::err("Use a dedicated idle target. Existing MANGO runtime left untouched.");
    }
    bool baseline = spec.base == "baseline", judged = spec.judged;
    bool planning_before;
    {
        std::lock_guard<std::mutex> action(shared->planning_action);
        shared->scenario_running = true;
        planning_before = shared->optimizer_on.exchange(false);
    }
    auto names = all_names(battery);
    if (isolated || interactive) {
        names.clear();
        for (auto &w : sc0["workloads"].items()) names.push_back(w["name"].str_or(""));
    }
    bool owns_recorder = false, started_governor = false;
    auto result = [&]() -> R {
        if (shared->cancel_job) return R::err("Stopped by operator");
        auto total = target_ram(a, host);
        if (!total) return R::err(total.error());
        if (total.value() / MIB < sc0["min_ram_mib"].u64_or(0))
            return R::err("target has insufficient RAM for " + name + " (minimum " +
                          std::to_string(sc0["min_ram_mib"].u64_or(0)) + " MiB)");
        double ram_k = ram_scale(battery, sc0, total.value());
        Value scaled = scale_scenario(battery, sc0, ram_k);
        const Value &sc = scaled;
        note(*shared, "preparing", obj({{"name", name}, {"mode", mode}, {"title", sc["title"]}, {"description", sc["description"]}, {"seconds", seconds},
                                        {"expect", sc["expect"]}, {"faults", sc["faults"]}}));
        auto f = apply_fault(*shared, "clear");
        if (!f) return R::err(f.error());
        reset_ladder(*shared);
        if (interactive) {
            // Do not stop an existing workload just because someone clicked Run.
            auto check = ssh_run(a, "root", host, "p=$(pidin -F %N) || exit 1; "
                "if echo \"$p\" | grep -qE '(^|/)(memgov|memgov-guard|" + join(names, "|") +
                ")[[:space:]]*$'; then echo BUSY; elif [ $? -eq 1 ]; then echo READY; else exit 1; fi", TIMEOUT_S);
            if (!check || trim(check.value()) != "READY")
                return R::err("Cannot start: check target for running workloads and verify root SSH.");
        } else if (auto r = ssh_run(a, "root", host, stop_command(names), TIMEOUT_S); !r) return R::err(r.error());
        std::string config = spec.config;
        const Object *ram_cfg = battery["ram_scaling"]["config"].as_object();
        if (ram_k > 1.0 && ram_cfg && !ram_cfg->empty()) {
            std::string ram_config = "ram-" + config;
            auto c = scaled_config_command(battery, config, ram_config, ram_k);
            if (!c) return R::err(c.error());
            if (auto r = ssh_run(a, "root", host, c.value(), TIMEOUT_S); !r) return R::err(r.error());
            config = ram_config;
        }
        if (shared->cancel_job) return R::err("Stopped by operator");
        shared->dry_run = baseline;
        shared->optimizer_on = spec.base != "rules";
        std::string start = std::string("cd ") + ROOT_DIR + "; (nohup ./memgov-guard -- ./memgov -c " + config + (baseline ? " -n" : "") +
                            " > /tmp/memgov-guard.log 2>&1 < /dev/null &); sleep 1; ./memgovctl status";
        started_governor = true;
        auto out = ssh_run(a, "root", host, start, TIMEOUT_S);
        if (!out) return R::err(out.error());
        std::optional<Value> hello;
        for (auto &l : split(out.value(), '\n'))
            if (contains(l, "\"hello\"")) {
                hello = Value::parse(trim(l));
                break;
            }
        if (!hello) return R::err("memgov did not start: " + out.value());
        int64_t pid = (*hello)["memgov_pid"].i64_or(0);
        if (auto t = (*hello)["total"].as_u64(); t && *t != total.value())
            return R::err("memgov reports " + (*hello)["total"].dump() + " bytes of RAM, /proc/vm/stats " + std::to_string(total.value()));
        // the link reconnects by itself; wait until it streams from this memgov
        auto t0 = Clock::now();
        while (true) {
            {
                std::lock_guard<std::mutex> g(shared->store_m);
                const Store &st = shared->store;
                bool streaming = st.hello && (*st.hello)["memgov_pid"].as_i64() == std::optional<int64_t>(pid);
                bool started = st.start_event && (*st.start_event)["pid"].as_i64() == std::optional<int64_t>(pid);
                // normally the start event (config) arrives with the backlog; do not wait forever for it
                if (st.status.connected && streaming && (started || sys::secs_since(t0) > 8.0)) break;
            }
            if (shared->cancel_job) return R::err("Stopped by operator");
            if (sys::secs_since(t0) > 20.0) return R::err("the live link did not pick up the new memgov within 20 s");
            sys::sleep_s(0.2);
        }
        reset_ladder(*shared);
        auto git = sys::run({"git", "status", "--porcelain"});
        Value dirty = git.started && git.code == 0 ? Value(!git.out.empty()) : Value();
        auto commit = git_commit();
        Value meta = obj({{"tool", "memgov-studio"}, {"version", STUDIO_VERSION_STR}, {"mode", "scenario"}, {"scenario", sc}, {"scenario_mode", mode},
                          {"target", a.user + "@" + host + ":" + std::to_string(a.port)}, {"created_utc", utc_stamp(sys::now_unix())},
                          {"git_commit", commit ? Value(*commit) : Value()},
                          // what the caller asked for, and what memgov found itself running on (memgov-identify)
                          {"target_profile", a.target_profile ? Value(*a.target_profile) : Value()},
                          {"platform", hello->get("platform") ? *hello->get("platform") : Value()}, {"working_tree_dirty", dirty},
                          {"planning", obj({{"engine", SOLVER_ENGINE}, {"interval_s", a.interval_s}, {"reserve_mib", a.reserve_mib}})},
                          {"ram", obj({{"total_bytes", (unsigned long long)total.value()}, {"reference_mib", battery["ram_scaling"]["reference_mib"]},
                                       {"scale", ram_k}, {"memgov_config", config}})}});
        std::string error;
        auto rec = Recorder::create(sys::fs::u8path(a.sessions), name + "-" + mode, meta, &error);
        if (!rec) return R::err("cannot create the session: " + error);
        sys::fs::path dir = rec->dir;
        {
            std::optional<Value> se, he;
            {
                std::lock_guard<std::mutex> g(shared->store_m);
                se = shared->store.start_event;
                he = shared->store.hello;
            }
            for (auto *v : {&se, &he})
                if (*v) rec->write((*v)->dump(), **v);
            {
                std::lock_guard<std::mutex> g(shared->store_m);
                shared->store.status.recording = sys::path_str(dir);
            }
            std::lock_guard<std::mutex> g(shared->recorder_m);
            shared->recorder = std::move(rec);
            owns_recorder = true;
        }
        note(*shared, "running", obj({{"name", name}, {"mode", mode}, {"title", sc["title"]}, {"description", sc["description"]}, {"seconds", seconds},
                                      {"expect", sc["expect"]}, {"faults", sc["faults"]}, {"session", sys::path_str(dir)}}));
        if (shared->cancel_job) return R::err("Stopped by operator");
        auto started = Clock::now();
        if (auto r = ssh_run(a, "qnxuser", host, workload_command(sc, spec.vars), TIMEOUT_S); !r) return R::err(r.error());
        // A delayed shell must have exec'd before cleanup by program name.
        double last_launch = 0;
        for (auto &w : sc["workloads"].items()) last_launch = std::max(last_launch, w["start_s"].f64_or(0.0));
        auto wait_until = [&](double deadline) {
            while (sys::secs_since(started) < deadline) {
                if (shared->cancel_job) {
                    if (last_launch > 0) sys::sleep_s(std::max(0.0, last_launch + 0.25 - sys::secs_since(started)));
                    return false;
                }
                sys::sleep_s(std::min(0.2, std::max(0.0, deadline - sys::secs_since(started))));
            }
            return !shared->cancel_job.load();
        };
        // faults on time (relative to the workload start)
        std::vector<std::pair<double, std::string>> faults;
        for (auto &fv : sc["faults"].items()) {
            auto at = fv["at_s"].as_f64();
            auto fs = fv["fault"].as_str();
            if (at && fs) faults.push_back({*at, *fs});
        }
        std::stable_sort(faults.begin(), faults.end(), [](auto &x, auto &y) { return x.first < y.first; });
        for (auto &[at, fault] : faults) {
            if (!wait_until(at)) return R::err("Stopped by operator");
            if (judged) {
                auto r = apply_fault(*shared, fault);
                if (!r) return R::err("fault " + fault + " failed: " + r.error());
                note(*shared, "fault", obj({{"name", name}, {"fault", fault}, {"result", r.value()}}));
            }
        }
        if (!wait_until(seconds + 2.0)) return R::err("Stopped by operator");
        if (auto r = apply_fault(*shared, "clear"); !r) return R::err(r.error());
        auto logs = ssh_run(a, "root", host, stop_command(names), TIMEOUT_S);
        if (!logs) return R::err(logs.error());
        started_governor = false;
        for (auto &w : sc["workloads"].items()) {
            auto wn = w["name"].as_str();
            if (!wn) continue;
            auto text = ssh_run(a, "qnxuser", host, "cat /tmp/memgov-sc-" + *wn + ".log", TIMEOUT_S);
            if (!text) return R::err(text.error());
            if (!sys::write_file(dir / sys::fs::u8path(*wn + ".log"), text.value())) return R::err("cannot write " + *wn + ".log");
        }
        if (auto text = ssh_run(a, "root", host, "cat /tmp/memgov-guard.log", TIMEOUT_S)) sys::write_file(dir / "memgov-guard.log", text.value());
        std::unique_ptr<Recorder> r;
        {
            std::lock_guard<std::mutex> g(shared->recorder_m);
            r = std::move(shared->recorder);
        }
        if (!r) return R::err("recording vanished");
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            shared->store.status.recording.reset();
        }
        std::string dir_s = sys::path_str(dir);
        auto summary = summarize(dir_s);
        std::string err;
        std::pair<bool, std::vector<Value>> judged_rows;
        if (!summary) err = summary.error();
        else {
            auto as = assess(sc, mode, summary.value());
            if (!as) err = as.error();
            else judged_rows = as.value();
        }
        if (!err.empty()) {
            r->finish(obj({{"stopped", "error"}, {"error", err}}));
            return R::err(dir_s + ": " + err);
        }
        Array rows(judged_rows.second.begin(), judged_rows.second.end());
        Value result = obj({{"name", name}, {"mode", mode}, {"judged", judged}, {"title", sc["title"]}, {"pass", judged_rows.first}, {"results", Value(rows)},
                            {"session", dir_s}, {"summary", summary.value()}, {"vm_after", trim(logs.value())}, {"ram_scale", ram_k}});
        if (!r->finish(obj({{"stopped", "scenario"}, {"scenario", name}, {"mode", mode}, {"pass", judged_rows.first}})))
            return R::err("cannot finish the session");
        if (!sys::write_file(dir / "scenario.json", result.pretty())) return R::err("cannot write scenario.json");
        return result;
    }();
    if (!result && owns_recorder) {
        std::unique_ptr<Recorder> r;
        {
            std::lock_guard<std::mutex> g(shared->recorder_m);
            r = std::move(shared->recorder);
        }
        if (r) r->finish(obj({{"stopped", "error"}}));
        {
            std::lock_guard<std::mutex> g(shared->store_m);
            shared->store.status.recording.reset();
        }
        apply_fault(*shared, "clear");
    }
    if (!result && started_governor) {
        auto cleanup = ssh_run(a, "root", host, stop_command(names), TIMEOUT_S);
        if (!cleanup) result = R::err(result.error() + "; target cleanup unconfirmed: " + cleanup.error());
    }
    shared->dry_run = a.dry_run;
    shared->optimizer_on = planning_before;
    shared->scenario_running = false;
    if (result)
        note(*shared, "done", obj({{"name", name}, {"mode", mode}, {"pass", result.value()["pass"]}, {"results", result.value()["results"]},
                                   {"session", result.value()["session"]}}));
    else note(*shared, "error", obj({{"name", name}, {"mode", mode}, {"error", result.error()}}));
    return result;
}

std::string markdown(const std::vector<Value> &results) {
    std::string s = "| Scenario | Round | Mode | Result | Checks |\n|---|---|---|---|---|\n";
    for (auto &r : results) {
        std::vector<std::string> checks;
        for (auto &c : r["results"].items()) {
            auto a = c["actual"].as_f64();
            std::string actual = a ? (std::fmod(*a, 1.0) == 0.0 ? sfmt("%.0f", *a) : sfmt("%.3f", *a)) : "no data";
            checks.push_back(std::string(c["pass"] == true ? "PASS" : "FAIL") + " " + c["metric"].str_or("") + " " + c["op"].str_or("") + " " +
                             c["value"].dump() + ": " + actual);
        }
        std::string verdict;
        if (r.get("error")) verdict = "ERROR: " + r["error"].str_or("");
        else if (r["judged"] != true && r["mode"] != "managed") verdict = "recorded (" + r["mode"].str_or("") + ")";
        else verdict = r["pass"] == true ? "PASS" : "FAIL";
        auto k = r["ram_scale"].as_f64();
        std::string mode = k && *k > 1.0 ? r["mode"].str_or("") + " (sizes x" + fmt_display(*k) + ")" : r["mode"].str_or("");
        auto round = r["round"].as_u64();
        s += "| " + r["name"].str_or("") + " | " + (round ? std::to_string(*round) : "-") + " | " + mode + " | " + verdict + " | " + join(checks, "<br>") +
             " |\n";
    }
    return s;
}

} // namespace scenario
} // namespace mg
