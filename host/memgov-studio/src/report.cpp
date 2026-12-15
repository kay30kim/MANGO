#include "report.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <map>

#include "session.hpp"
#include "sys.hpp"

namespace mg {

namespace fs = sys::fs;
using detail::pct;

std::string base_name(const std::string &path) {
    std::string p = path;
    while (p.size() > 1 && (p.back() == '/' || p.back() == '\\')) p.pop_back();
    return fs::u8path(p).filename().u8string();
}

static bool is_dir(const std::string &p) {
    std::error_code ec;
    return fs::is_directory(fs::u8path(p), ec);
}
static bool path_exists(const fs::path &p) {
    std::error_code ec;
    return fs::exists(p, ec);
}
static fs::path join(const std::string &dir, const char *name) { return fs::u8path(dir) / name; }
static uint64_t u(const Value &v, const char *k) { return v[k].u64_or(0); }

static std::vector<std::string> lines_of(const std::string &text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find('\n', start);
        std::string l = text.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(std::move(l));
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return out;
}

namespace detail {

std::optional<uint64_t> pct(const std::vector<uint64_t> &sorted, double p) {
    if (sorted.empty()) return std::nullopt;
    size_t idx = std::clamp((size_t)std::ceil((double)sorted.size() * p), (size_t)1, sorted.size()) - 1;
    return sorted[idx];
}

static std::optional<double> pct_f(const std::vector<double> &sorted, double p) {
    if (sorted.empty()) return std::nullopt;
    size_t idx = std::clamp((size_t)std::ceil((double)sorted.size() * p), (size_t)1, sorted.size()) - 1;
    return sorted[idx];
}

Result<Value> terminal_counters(const std::string &log, const Value &streamed) {
    auto ls = lines_of(log);
    std::string line;
    for (auto it = ls.rbegin(); it != ls.rend(); ++it)
        if (!trim(*it).empty()) { line = *it; break; }
    if (!starts_with(line, "cluster: done ")) return Result<Value>::err("cluster.log is missing its terminal counters");
    auto fields = split_ws(line.substr(14));
    Value items = Value::object();
    for (const char *key : {"frames", "missed", "alloc_fail", "late"}) {
        std::optional<uint64_t> n;
        bool found = false;
        for (auto &f : fields) {
            size_t eq = f.find('=');
            if (eq == std::string::npos || f.substr(0, eq) != key) continue;
            found = true;
            n = parse_u64(f.substr(eq + 1));
            break;
        }
        if (!found || !n) return Result<Value>::err("invalid cluster terminal counters");
        auto prev = streamed[key].as_u64();
        if (prev && *prev > *n) return Result<Value>::err("cluster terminal counters precede stream counters");
        items[key] = Value((unsigned long long)*n);
    }
    uint64_t missed = *items["missed"].as_u64(), frames = *items["frames"].as_u64();
    uint64_t af = *items["alloc_fail"].as_u64(), late = *items["late"].as_u64();
    if (af + late < af || af + late != missed || missed > frames || frames == 0) return Result<Value>::err("inconsistent cluster terminal counters");
    auto pf = streamed["frames"].as_u64(), pm = streamed["missed"].as_u64();
    if (pf && pm && missed - *pm > frames - *pf) return Result<Value>::err("cluster has more new misses than additional attempts");
    // @@C reports once per second on the target's monotonic clock. The first and last partial
    // seconds lie outside this observed span, even on a complete run.
    std::optional<uint64_t> first, last;
    for (auto &l : ls) {
        if (!starts_with(l, "@@C t_ns=")) continue;
        auto toks = split_ws(l.substr(9));
        if (toks.empty()) continue;
        auto t = parse_u64(toks[0]);
        if (!t) continue;
        if (!first) first = t;
        last = t;
    }
    if (first) {
        if (*last < *first) return Result<Value>::err("cluster report clock went backwards");
        items["report_span_ns"] = Value((unsigned long long)(*last - *first));
    }
    return items;
}

Result<Object> read_services(const std::string &dir) {
    Object out;
    if (!is_dir(dir)) return out;
    std::vector<fs::path> logs;
    std::error_code ec;
    for (auto it = fs::directory_iterator(fs::u8path(dir), ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().extension() == ".log") logs.push_back(it->path());
    if (ec) return Result<Object>::err(ec.message());
    std::sort(logs.begin(), logs.end());
    for (auto &path : logs) {
        std::string text;
        if (!sys::read_file(path, text)) return Result<Object>::err("cannot read " + sys::path_str(path));
        auto ls = lines_of(text);
        const std::string *line = nullptr;
        for (auto it = ls.rbegin(); it != ls.rend(); ++it)
            if (starts_with(*it, "{\"service\":")) { line = &*it; break; }
        if (!line) continue;
        std::string e;
        auto v = Value::parse(*line, &e);
        if (!v) return Result<Object>::err(sys::path_str(path) + ": bad service line: " + e);
        auto name = (*v)["service"].as_str();
        if (!name) return Result<Object>::err("service line without a name");
        // SDV service summaries have their own schema; do not interpret them as tile-service logs.
        if ((*name == "surround-view" || *name == "nav-maps" || *name == "assistant" ||
             *name == "ota-agent" || *name == "fleet-sync") &&
            path.filename().u8string() == *name + ".log") continue;
        for (const char *key : {"requests", "expected_requests", "on_time", "late", "checksum", "peak_cache_bytes"})
            if (!(*v)[key].is_u64()) return Result<Object>::err(sys::path_str(path) + ": service line misses " + key);
        out[*name] = *v;
    }
    return out;
}

Result<Object> elastic_summary(const std::string &dir, const std::vector<Value> &recs) {
    auto sv = read_services(dir);
    if (!sv) return Result<Object>::err(sv.error());
    const Object &services = sv.value();
    Object m;
    const std::pair<const char *, const char *> maps[] = {
        {"tile_requests", "requests"}, {"tile_expected_requests", "expected_requests"}, {"tile_on_time_percent", "on_time_percent"},
        {"tile_late", "late"}, {"tile_checksum", "checksum"}, {"tile_p99_us", "p99_us"}, {"tile_max_us", "max_us"},
        {"tile_peak_cache_bytes", "peak_cache_bytes"}, {"tile_alloc_fails", "alloc_fails"}, {"tile_grants", "grants"},
        {"tile_denied", "denied"}, {"tile_reclaims", "reclaims"}, {"tile_released_bytes", "released_bytes"},
        {"tile_service_mean_us", "service_mean_us"}, {"tile_warm_short", "warm_short"},
    };
    for (auto &mk : maps) {
        Object v;
        for (auto &kv : services) v[kv.first] = kv.second[mk.second];
        m[mk.first] = Value(v);
    }
    // every service did exactly the work it was given (0 = all complete)
    size_t incomplete = 0;
    std::optional<double> min_on_time;
    for (auto &kv : services) {
        if (kv.second["requests"] != kv.second["expected_requests"]) incomplete++;
        if (auto x = kv.second["on_time_percent"].as_f64()) min_on_time = min_on_time ? std::min(*min_on_time, *x) : *x;
    }
    m["tile_services"] = Value((unsigned long long)services.size());
    m["tile_services_incomplete"] = Value((unsigned long long)incomplete);
    m["tile_min_on_time_percent"] = Value(min_on_time);
    m["tile"] = Value(services);

    auto events = [&](const char *k) {
        std::vector<const Value *> v;
        for (auto &r : recs)
            if (r["type"] == "event" && r["kind"] == k) v.push_back(&r);
        return v;
    };
    auto sum = [&](const char *k, const char *f) {
        uint64_t s = 0;
        for (auto r : events(k)) s += (*r)[f].u64_or(0);
        return s;
    };
    std::vector<const Value *> acks;
    for (auto r : events("reclaim_ack"))
        if ((*r)["stale"] != true) acks.push_back(r);
    std::vector<double> ack_ms, wait;
    for (auto r : acks)
        if (auto x = (*r)["ms"].as_f64()) ack_ms.push_back(*x);
    std::sort(ack_ms.begin(), ack_ms.end());
    for (auto r : events("grant"))
        if (auto x = (*r)["wait_ms"].as_f64()) wait.push_back(*x);
    std::sort(wait.begin(), wait.end());
    // invariant: memgov never credits more than the donor acknowledged or its private memory dropped
    size_t over_credit = 0, refusals = 0, after_reclaim = 0, stale = 0;
    uint64_t acked = 0, observed = 0, credited = 0;
    for (auto r : acks) {
        uint64_t c = (*r)["credited"].u64_or(0);
        if (c > (*r)["acked"].u64_or(0) || c > (*r)["observed"].u64_or(0)) over_credit++;
        if ((*r)["refused"] == true) refusals++;
        acked += (*r)["acked"].u64_or(0);
        observed += (*r)["observed"].u64_or(0);
        credited += (*r)["credited"].u64_or(0);
    }
    for (auto r : events("grant"))
        if ((*r)["credited"].u64_or(0) > 0) after_reclaim++;
    for (auto r : events("reclaim_ack"))
        if ((*r)["stale"] == true) stale++;
    auto n = [](size_t x) { return Value((unsigned long long)x); };
    m["grant_requests"] = n(events("grant_request").size());
    m["grants"] = n(events("grant").size());
    m["grants_denied"] = n(events("grant_denied").size());
    m["granted_bytes"] = Value((unsigned long long)sum("grant", "granted"));
    m["grants_after_reclaim"] = n(after_reclaim);
    m["reclaim_requests"] = n(events("reclaim_request").size());
    m["reclaim_acks"] = n(acks.size());
    m["reclaim_refusals"] = n(refusals);
    m["reclaim_stale_acks"] = n(stale);
    m["reclaim_timeouts"] = n(events("reclaim_timeout").size());
    m["reclaim_asked_bytes"] = Value((unsigned long long)sum("reclaim_request", "asked"));
    m["reclaim_acked_bytes"] = Value((unsigned long long)acked);
    m["reclaim_observed_bytes"] = Value((unsigned long long)observed);
    m["reclaim_credited_bytes"] = Value((unsigned long long)credited);
    m["reclaim_over_credit"] = n(over_credit);
    m["reclaim_ack_ms_p50"] = Value(pct_f(ack_ms, 0.5));
    m["reclaim_ack_ms_max"] = ack_ms.empty() ? Value() : Value(ack_ms.back());
    m["grant_wait_ms_p50"] = Value(pct_f(wait, 0.5));
    m["grant_wait_ms_max"] = wait.empty() ? Value() : Value(wait.back());
    return m;
}

Result<Value> ota_arm(const Value &log, const std::string &strategy, const std::vector<const Value *> &samples) {
    auto number = [&](const char *key) -> Result<uint64_t> {
        auto x = log[key].as_u64();
        if (!x) return Result<uint64_t>::err("OTA " + strategy + ": missing " + key);
        return *x;
    };
    uint64_t vals[5];
    const char *keys[5] = {"pid", "resident_from_ns", "resident_until_ns", "bytes", "buffer_bytes"};
    for (int i = 0; i < 5; i++) {
        auto r = number(keys[i]);
        if (!r) return Result<Value>::err(r.error());
        vals[i] = r.value();
    }
    uint64_t pid = vals[0], start = vals[1], end = vals[2], bytes = vals[3], capacity = vals[4];
    bool capacity_ok = strategy == "whole" ? capacity == bytes
                       : strategy == "stream" ? capacity == std::min<uint64_t>(bytes, 256 * 1024)
                       : strategy == "adaptive" ? capacity > 0 && capacity <= bytes
                                                : false;
    if (log["strategy"] != strategy || bytes == 0 || pid == 0 || start >= end || !capacity_ok)
        return Result<Value>::err("invalid OTA verifier result");
    std::string name = "ota-" + strategy;
    std::map<uint64_t, std::pair<uint64_t, uint64_t>> readings;
    for (auto sample : samples) {
        uint64_t t = (*sample)["t_ns"].u64_or(0);
        if (t < start || t >= end) continue;
        for (auto &p : (*sample)["procs"].items()) {
            if (p["pid"].as_u64() == std::optional<uint64_t>(pid) && p["name"] == name && p["class"] == "background") {
                auto priv = p["private"].as_u64();
                if (!priv) return Result<Value>::err("missing QNX private bytes");
                auto total = (*sample)["total"].as_u64(), free = (*sample)["free"].as_u64();
                if (!total || !free || *total < *free) return Result<Value>::err("invalid system RAM sample");
                readings[t] = {*priv, *total - *free};
            }
        }
    }
    bool bad = readings.size() < 2;
    uint64_t max_priv = 0, max_used = 0;
    for (auto &kv : readings) {
        if (kv.second.first < capacity || kv.second.first > kv.second.second) bad = true;
        max_priv = std::max(max_priv, kv.second.first);
        max_used = std::max(max_used, kv.second.second);
    }
    if (bad) return Result<Value>::err(sfmt("OTA %s: insufficient resident-buffer samples for PID %llu", strategy.c_str(), (unsigned long long)pid));
    auto crc = number("crc32");
    if (!crc) return Result<Value>::err(crc.error());
    auto service = number("service_ns");
    if (!service) return Result<Value>::err(service.error());
    return obj({{"bytes", (unsigned long long)bytes}, {"crc32", (unsigned long long)crc.value()}, {"buffer_bytes", (unsigned long long)capacity},
                {"private_bytes", (unsigned long long)max_priv}, {"system_used_bytes", (unsigned long long)max_used},
                {"samples", (unsigned long long)readings.size()}, {"service_ns", (unsigned long long)service.value()},
                {"memgov", log["memgov"]}, {"limit_bytes", log["limit_bytes"]}});
}

Result<Value> ota_compare(const Value &whole, const Value &stream, const std::vector<const Value *> &samples) {
    auto a = ota_arm(whole, "whole", samples);
    if (!a) return a;
    auto b = ota_arm(stream, "stream", samples);
    if (!b) return b;
    if (a.value()["bytes"] != b.value()["bytes"] || a.value()["crc32"] != b.value()["crc32"] || whole["pid"] == stream["pid"])
        return Result<Value>::err("OTA runs must finish identical work in separate processes");
    uint64_t before = *a.value()["private_bytes"].as_u64(), after = *b.value()["private_bytes"].as_u64();
    return obj({{"bytes", a.value()["bytes"]}, {"crc32", a.value()["crc32"]}, {"whole", a.value()}, {"stream", b.value()},
                {"private_factor", (double)before / (double)after}, {"saved_bytes", (long long)before - (long long)after},
                {"saved_percent", 100.0 * (1.0 - (double)after / (double)before)}});
}

} // namespace detail

// The workload log ends with its JSON result; anything before it (diagnostics) is ignored.
static Result<Value> last_json(const fs::path &path) {
    std::string text;
    if (!sys::read_file(path, text)) return Result<Value>::err("cannot read " + sys::path_str(path));
    auto ls = lines_of(text);
    for (auto it = ls.rbegin(); it != ls.rend(); ++it) {
        size_t a = it->find_first_not_of(" \t");
        if (a != std::string::npos && (*it)[a] == '{') {
            std::string e;
            auto v = Value::parse(*it, &e);
            if (!v) return Result<Value>::err(e);
            return *v;
        }
    }
    return Result<Value>::err("no JSON result in the workload log");
}

// The budget-aware verifier (ota-adaptive): what it was allowed, what it used, measured by QNX.
static Result<Value> read_adaptive(const std::string &dir, const std::vector<const Value *> &samples) {
    fs::path path = join(dir, "ota-adaptive.log");
    if (!path_exists(path)) return Value();
    auto log = last_json(path);
    if (!log) return log;
    auto arm = detail::ota_arm(log.value(), "adaptive", samples);
    if (!arm) return arm;
    uint64_t limit = log.value()["limit_bytes"].u64_or(0);
    auto priv = arm.value()["private_bytes"].as_u64();
    if (limit > 0 && priv && *priv > limit) return Result<Value>::err("ota-adaptive exceeded the limit it reported");
    arm.value()["within_limit"] = Value(limit == 0 || (priv && *priv <= limit));
    return arm;
}

static Result<Value> read_ota(const std::string &dir, const std::vector<const Value *> &samples) {
    fs::path whole = join(dir, "ota-whole.log"), stream = join(dir, "ota-stream.log");
    if (!path_exists(whole) && !path_exists(stream)) return Value();
    Value parsed[2];
    fs::path paths[2] = {whole, stream};
    for (int i = 0; i < 2; i++) {
        std::string text, e;
        if (!sys::read_file(paths[i], text)) return Result<Value>::err("cannot read " + sys::path_str(paths[i]));
        auto v = Value::parse(text, &e);
        if (!v) return Result<Value>::err(e);
        parsed[i] = *v;
    }
    return detail::ota_compare(parsed[0], parsed[1], samples);
}

// After a controller restart the workload can outlive its telemetry subscription. The workload's
// terminal counters cover that tail. Keep the stream count for audit.
static Result<std::pair<Value, const char *>> cluster_counters(const std::string &dir, const Value &streamed) {
    using R = Result<std::pair<Value, const char *>>;
    fs::path p = join(dir, "cluster.log");
    std::string log;
    if (!is_dir(dir) || !path_exists(p)) return R(std::make_pair(streamed, "stream"));
    if (!sys::read_file(p, log)) return R::err("cannot read " + sys::path_str(p));
    auto items = detail::terminal_counters(log, streamed);
    if (!items) return R::err(items.error());
    return R(std::make_pair(items.value(), "cluster.log"));
}

// Where the recording was made: memgov's own report (the "platform" event or the hello), and the
// target the caller asked for (meta.json). Sessions recorded before memgov reported its platform
// carry neither; they read "not recorded", never a guess.
static std::pair<Value, Value> platform_of(const std::string &dir, const std::vector<Value> &recs) {
    Value meta;
    if (is_dir(dir)) {
        std::string t;
        if (sys::read_file(join(dir, "meta.json"), t))
            if (auto v = Value::parse(t)) meta = *v;
    }
    const Value *reported = nullptr;
    for (auto it = recs.rbegin(); it != recs.rend() && !reported; ++it)
        if ((*it)["type"] == "event" && (*it)["kind"] == "platform") reported = &(*it)["platform"];
    for (auto it = recs.rbegin(); it != recs.rend() && !reported; ++it)
        if ((*it)["type"] == "hello" && (*it)["platform"].is_object()) reported = &(*it)["platform"];
    if (!reported && meta["platform"].is_object()) reported = &meta["platform"];
    Value platform;
    if (reported) {
        const Value &p = *reported;
        Value indicators;
        if (auto a = p["indicators"].as_array()) {
            Array texts;
            for (auto &i : *a)
                if (auto s = i["text"].as_str()) texts.push_back(*s);
            indicators = Value(texts);
        }
        platform = obj({{"detected", p["detected"].str_or("unknown")}, {"reasons", p["reasons"]}, {"indicators", indicators},
                        {"cpu", p["evidence"]["cpuid"]["brand"]}, {"cpus", p["evidence"]["syspage"]["cpus"]}});
    } else platform = obj({{"detected", "not recorded"}});
    Value profile = meta["target_profile"].as_str() ? Value(*meta["target_profile"].as_str()) : Value("not recorded");
    return {platform, profile};
}

Result<Value> summarize(const std::string &dir) {
    fs::path file = is_dir(dir) ? join(dir, "stream.ndjson") : fs::u8path(dir);
    std::string text;
    if (!sys::read_file(file, text)) return Result<Value>::err("cannot read " + sys::path_str(file));
    std::vector<Value> recs;
    {
        auto ls = lines_of(text);
        for (size_t i = 0; i < ls.size(); i++) {
            if (trim(ls[i]).empty()) continue;
            std::string e;
            auto v = Value::parse(ls[i], &e);
            if (!v) return Result<Value>::err(sfmt("stream line %zu: %s", i + 1, e.c_str()));
            if (!(*v)["type"].is_string()) return Result<Value>::err(sfmt("stream line %zu: missing record type", i + 1));
            recs.push_back(std::move(*v));
        }
    }
    std::vector<const Value *> samples, decisions, opt, control;
    for (auto &r : recs) {
        if (r["type"] == "sample") samples.push_back(&r);
        else if (r["type"] == "decision") decisions.push_back(&r);
        else if (r["type"] == "optimizer") opt.push_back(&r);
        else if (r["type"] == "control") control.push_back(&r);
    }
    if (samples.empty()) return Result<Value>::err("recording has no system samples");
    for (auto s : samples) {
        const Value &lv = (*s)["level"];
        if (!(*s)["t_ns"].is_u64() || !(*s)["free"].is_u64() || !(lv == "ok" || lv == "low" || lv == "critical"))
            return Result<Value>::err("system sample has invalid time, free memory or pressure level");
    }
    uint64_t t_first = u(*samples.front(), "t_ns"), t_last = u(*samples.back(), "t_ns");
    bool dry_run = false;
    for (auto s : samples)
        if ((*s)["dry_run"] == true) dry_run = true;
    // The mode every sample agrees on; unknown when samples disagree or carry no flag.
    const std::optional<bool> first_mode = (*samples.front())["dry_run"].as_bool();
    bool uniform_mode = first_mode.has_value();
    for (auto s : samples)
        if ((*s)["dry_run"].as_bool() != first_mode) { uniform_mode = false; break; }
    std::optional<bool> observed_mode;
    if (uniform_mode) observed_mode = first_mode.value();

    uint64_t min_free = UINT64_MAX;
    uint64_t level_ns[3] = {0, 0, 0};
    std::optional<uint64_t> interval_ns;
    for (auto &r : recs)
        if (r["type"] == "hello") {
            auto ms = r["interval_ms"].as_u64();
            if (ms && *ms > 0 && *ms <= UINT64_MAX / 1000000ull) interval_ns = *ms * 1000000ull;
            break;
        }
    uint64_t unobserved_ns = 0;
    // Time-weight the sampled system usage over the observed recording.
    long double used_byte_ns = 0;
    bool known_usage = true;
    for (size_t i = 0; i + 1 < samples.size(); i++) {
        uint64_t a = u(*samples[i], "t_ns"), b = u(*samples[i + 1], "t_ns");
        if (b < a) return Result<Value>::err("system sample time went backwards");
        uint64_t dt = b - a;
        if (interval_ns && dt > (*interval_ns > UINT64_MAX / 3 ? UINT64_MAX : *interval_ns * 3)) {
            unobserved_ns += dt;
            continue;
        }
        const auto total = (*samples[i])["total"].as_u64();
        const auto free = u(*samples[i], "free");
        if (!total || *total < free) known_usage = false;
        else used_byte_ns += static_cast<long double>(*total - free) * dt;
        const Value &lv = (*samples[i])["level"];
        level_ns[lv == "low" ? 1 : lv == "critical" ? 2 : 0] += dt;
    }
    for (auto s : samples) min_free = std::min(min_free, u(*s, "free"));
    auto peak_private = [&](const char *name) {
        uint64_t m = 0;
        for (auto s : samples)
            for (auto &p : (*s)["procs"].items())
                if (p["name"] == name) m = std::max(m, u(p, "private"));
        return m;
    };

    // The critical renderer reports cumulative counters once per second.
    const Value *cluster = nullptr;
    for (auto &r : recs)
        if (r["type"] == "event" && r["kind"] == "report" && (r["subscriber"] == "cluster" || r["name"] == "cluster")) cluster = &r;
    static const Value null_value;
    const Value &streamed = cluster ? (*cluster)["items"] : null_value;
    auto cc = cluster_counters(dir, streamed);
    if (!cc) return Result<Value>::err(cc.error());
    const Value items = cc.value().first;
    const char *source = cc.value().second;
    auto frames = items["frames"].as_u64();
    std::optional<uint64_t> on_time;
    if (frames) {
        auto af = items["alloc_fail"].as_u64(), late = items["late"].as_u64();
        if (af && late && *frames >= *af && *frames - *af >= *late) on_time = *frames - *af - *late;
    }
    std::optional<double> frame_pct;
    if (on_time && frames && *frames > 0) frame_pct = 100.0 * (double)*on_time / (double)*frames;
    uint64_t nav_released = 0, nav_drops = 0, ota_fails = 0, leak_fails = 0;
    for (auto &r : recs) {
        if (r["kind"] != "report") continue;
        if (r["subscriber"] == "nav-cache") {
            nav_released += u(r, "released");
            if (auto x = r["items"]["drops"].as_u64()) nav_drops = std::max(nav_drops, *x);
        }
        if (r["subscriber"] == "ota-update")
            if (auto x = r["items"]["fails"].as_u64()) ota_fails = std::max(ota_fails, *x);
        if (r["subscriber"] == "media-indexer")
            if (auto x = r["items"]["fails"].as_u64()) leak_fails = std::max(leak_fails, *x);
    }

    // Leak containment: time from the leaker appearing to its freeze.
    std::optional<uint64_t> leaker_seen;
    for (auto &r : recs)
        if (r["type"] == "event" && r["name"] == "media-indexer") leaker_seen = leaker_seen ? std::min(*leaker_seen, u(r, "t_ns")) : u(r, "t_ns");
    const Value *leak_cap = nullptr;
    for (auto d : decisions)
        if ((*d)["name"] == "media-indexer" && (*d)["action"] == "cap") { leak_cap = d; break; }
    std::optional<uint64_t> freeze_after_ns;
    if (leaker_seen && leak_cap) {
        uint64_t t = u(*leak_cap, "t_ns");
        freeze_after_ns = t > *leaker_seen ? t - *leaker_seen : 0;
    }

    std::vector<uint64_t> lat, free_lat, react;
    for (auto d : decisions) {
        if ((*d)["trigger"] != "request" && d->get("latency_ns")) lat.push_back(u(*d, "latency_ns"));
        if ((*d)["trigger"] == "free_trigger") free_lat.push_back(u(*d, "latency_ns"));
        // Reaction latency: only decisions a kernel trigger started (free-memory level crossed, a
        // process grew 16 MiB), from the trigger to the limit applied. Tick decisions wait for the
        // 500 ms sampling tick and would hide how fast memgov reacts.
        if ((*d)["trigger"] == "free_trigger" || (*d)["trigger"] == "growth_trigger")
            if (auto x = (*d)["latency_ns"].as_u64()) react.push_back(*x);
    }
    std::sort(lat.begin(), lat.end());
    std::sort(free_lat.begin(), free_lat.end());
    std::sort(react.begin(), react.end());
    auto count = [&](auto pred) {
        size_t n = 0;
        for (auto d : decisions)
            if (pred(*d)) n++;
        return (unsigned long long)n;
    };

    // Each restart creates a fresh cumulative CPU counter: add up each memgov lifetime separately.
    std::optional<uint64_t> cpu_total = 0;
    uint64_t lifetimes = 0;
    std::optional<std::tuple<uint64_t, uint64_t, uint64_t>> segment;  // (pid, first cpu, last cpu)
    auto add_segment = [&]() {
        if (!segment || !cpu_total) return;
        auto [p, first, last] = *segment;
        (void)p;
        if (last < first) cpu_total.reset();
        else cpu_total = *cpu_total + (last - first);
    };
    for (auto s : samples) {
        auto pid = (*s)["memgov"]["pid"].as_u64(), cpu = (*s)["memgov"]["cpu_ns"].as_u64();
        if (!pid || !cpu) {
            cpu_total.reset();
            break;
        }
        if (segment && std::get<0>(*segment) == *pid) std::get<2>(*segment) = *cpu;
        else {
            add_segment();
            lifetimes++;
            segment = std::make_tuple(*pid, *cpu, *cpu);
        }
    }
    add_segment();

    // RAM economy: the most RAM in use at once, and the most held by non-critical managed processes
    // together (what a policy can actually take back or deny).
    std::optional<uint64_t> total_bytes;
    for (auto s : samples)
        if (auto t = (*s)["total"].as_u64()) total_bytes = total_bytes ? std::max(*total_bytes, *t) : *t;
    std::optional<uint64_t> peak_used;
    if (total_bytes && min_free != UINT64_MAX) peak_used = *total_bytes > min_free ? *total_bytes - min_free : 0;
    uint64_t peak_noncritical = 0, mg_private = 0;
    for (auto s : samples) {
        uint64_t sum = 0;
        for (auto &p : (*s)["procs"].items())
            if (p["protected"].i64_or(0) == 0 && (p["class"] == "normal" || p["class"] == "background"))
                if (auto x = p["private"].as_u64()) sum += *x;
        peak_noncritical = std::max(peak_noncritical, sum);
        mg_private = std::max(mg_private, u((*s)["memgov"], "private"));
    }
    uint64_t span = t_last > t_first ? t_last - t_first : 0;

    std::vector<uint64_t> opt_us;
    size_t n_proposals = 0, n_sent = 0;
    Object planners;
    for (auto o : opt) {
        opt_us.push_back(u(*o, "elapsed_us"));
        for (auto &p : (*o)["proposals"].items()) {
            n_proposals++;
            if (p["verdict"] == "sent") n_sent++;
        }
        std::string k = (*o)["planner"].str_or("grid");
        planners[k] = Value((unsigned long long)(planners[k].u64_or(0) + 1));
    }
    std::sort(opt_us.begin(), opt_us.end());

    // Planner forecast check on real data: the lowest free RAM the planner predicted for the next
    // horizon (for the plan that was in force: its best plan if a proposal was sent, else the
    // current one) against the lowest free RAM actually sampled in that window. Positive error =
    // the planner expected more free RAM than there was (optimistic). Windows that run past the
    // end of the recording are skipped.
    std::vector<int64_t> forecast;
    std::vector<uint64_t> stable_errors;
    size_t intervened_windows = 0;
    for (auto o : opt) {
        uint64_t t = u(*o, "t_ns");
        uint64_t hs = (*o)["horizon_s"].u64_or(30);
        uint64_t horizon = hs > UINT64_MAX / 1000000000ull ? UINT64_MAX : hs * 1000000000ull;
        if (t == 0 || (t > UINT64_MAX - horizon ? UINT64_MAX : t + horizon) > t_last) continue;
        bool sent = false;
        for (auto &p : (*o)["proposals"].items())
            if (p["verdict"] == "sent") sent = true;
        auto predicted = (*o)["predicted"][sent ? "best" : "current"]["min_free"].as_u64();
        if (!predicted) continue;
        std::optional<uint64_t> actual;
        for (auto s : samples) {
            uint64_t ts = u(*s, "t_ns");
            if (ts > t && ts <= t + horizon) actual = actual ? std::min(*actual, u(*s, "free")) : u(*s, "free");
        }
        if (actual) {
            auto e = (int64_t)*predicted - (int64_t)*actual;
            forecast.push_back(e);
            // Observational error, not an isolated validation of a counterfactual.
            bool intervened = sent;
            for (auto d : decisions) {
                auto dt = u(*d, "t_ns");
                if (dt <= t || dt > t + horizon || (*d)["applied"] != true) continue;
                intervened = true;
                break;
            }
            if (intervened) ++intervened_windows;
            else stable_errors.push_back(e < 0 ? (uint64_t)(-(e + 1)) + 1 : (uint64_t)e);
        }
    }
    std::vector<uint64_t> abs_err;
    for (auto e : forecast) abs_err.push_back(e < 0 ? (uint64_t)(-(e + 1)) + 1 : (uint64_t)e);
    std::sort(abs_err.begin(), abs_err.end());
    std::sort(stable_errors.begin(), stable_errors.end());
    std::vector<int64_t> signed_err = forecast;
    std::sort(signed_err.begin(), signed_err.end());
    Value bias = signed_err.empty() ? Value() : Value((long long)signed_err[(signed_err.size() - 1) / 2]);

    // Per-process numbers for the scenario expectations (maps keyed by process name).
    Object peak, fails, held, idle_returns, caps_by_process, caps_by_class, caps_by_source;
    std::map<std::pair<std::string, uint64_t>, uint64_t> previous_held;
    for (auto s : samples)
        for (auto &p : (*s)["procs"].items()) {
            if (p["protected"].i64_or(0) != 0 || p["class"] == "unmanaged") continue;
            std::string name = p["name"].str_or("?");
            auto priv = p["private"].as_u64();
            if (!priv) continue;
            uint64_t prev = peak.count(name) ? peak[name].u64_or(0) : 0;
            peak[name] = Value((unsigned long long)std::max(*priv, prev));
        }
    for (auto &r : recs) {
        if (!(r["type"] == "event" && r["kind"] == "report")) continue;
        std::string name = r["subscriber"].as_str() ? *r["subscriber"].as_str() : r["name"].str_or("?");
        if (auto b = r["items"]["held_bytes"].as_u64()) {
            uint64_t prev = held.count(name) ? held[name].u64_or(0) : 0;
            held[name] = Value((unsigned long long)std::max(*b, prev));
            // A memload step can return its own buffers in either leg. Track the
            // largest observed transition to idle separately from warning reports.
            if (auto pid = u(r, "pid")) {
                auto &last = previous_held[{name, pid}];
                if (last && !*b && r["items"]["target_bytes"].as_u64() == 0 && !u(r, "released")) {
                    uint64_t best = idle_returns.count(name) ? idle_returns[name].u64_or(0) : 0;
                    idle_returns[name] = Value((unsigned long long)std::max(best, last));
                }
                last = *b;
            }
        }
        auto f = r["items"]["fails"].as_u64();
        if (!f) f = r["items"]["alloc_fail"].as_u64();
        if (f) {
            uint64_t prev = fails.count(name) ? fails[name].u64_or(0) : 0;
            fails[name] = Value((unsigned long long)std::max(*f, prev));
        }
    }
    for (auto d : decisions) {
        if (!((*d)["action"] == "cap" && ((*d)["applied"] == true || (*d)["dry_run"] == true) && (*d)["rejected"] != true)) continue;
        std::pair<Object *, const char *> maps[] = {{&caps_by_process, "name"}, {&caps_by_class, "class"}, {&caps_by_source, "source"}};
        for (auto &mk : maps) {
            std::string k = (*d)[mk.second].str_or("?");
            uint64_t prev = mk.first->count(k) ? (*mk.first)[k].u64_or(0) : 0;
            (*mk.first)[k] = Value((unsigned long long)(prev + 1));
        }
    }
    auto event_kind = [&](const char *k) {
        size_t n = 0;
        for (auto &r : recs)
            if (r["type"] == "event" && r["kind"] == k) n++;
        return (unsigned long long)n;
    };
    size_t restarts = 0;
    uint64_t stale_cleared = 0;
    for (auto &r : recs) {
        if (r["type"] == "event" && r["kind"] == "start" && r.get("restart_note")) restarts++;
        if (r["type"] == "event" && r["kind"] == "stale_limits_cleared") stale_cleared += u(r, "cleared");
    }
    size_t fallbacks = 0, recoveries = 0;
    for (auto c : control) {
        if ((*c)["event"] == "fallback") fallbacks++;
        if ((*c)["event"] == "recovered") recoveries++;
    }
    auto ota_ram = read_ota(dir, samples);
    if (!ota_ram) return ota_ram;
    auto ota_adaptive = read_adaptive(dir, samples);
    if (!ota_adaptive) return ota_adaptive;
    Value cpu_pct;
    if (cpu_total && span > 0) cpu_pct = Value((unsigned long long)((unsigned __int128)*cpu_total * 100000u / span));
    bool prealloc_failed = false;
    if (is_dir(dir)) {
        std::string t;
        if (sys::read_file(join(dir, "cluster.log"), t)) prealloc_failed = contains(t, "preallocated FAILED");
    }
    auto opt_u = [](std::optional<uint64_t> x) { return x ? Value((unsigned long long)*x) : Value(); };
    auto last_u = [](const std::vector<uint64_t> &v) { return v.empty() ? Value() : Value((unsigned long long)v.back()); };
    Value sdv = Value::object();
    if (is_dir(dir)) {
        std::string carve;
        if (sys::read_file(join(dir, "soc-carveout.log"), carve)) {
            uint64_t first = 0, last = 0, smallest = UINT64_MAX, largest = 0, target = 0, count = 0;
            bool valid = true, terminal = false;
            auto field = [](const std::vector<std::string> &fields, const char *key) -> std::optional<uint64_t> {
                std::string prefix = std::string(key) + "=";
                for (auto &f : fields) if (starts_with(f, prefix)) return parse_u64(f.substr(prefix.size()));
                return std::nullopt;
            };
            for (auto &line : lines_of(carve)) {
                auto f = split_ws(line);
                if (starts_with(line, "@@M ")) {
                    auto t = field(f, "t_ns"), held = field(f, "held_bytes"), want = field(f, "target_bytes"), fails = field(f, "fails");
                    if (!t || !held || !want || !fails || *fails || (count && (*t < last || *want != target))) { valid = false; continue; }
                    if (!count) { first = *t; target = *want; }
                    last = *t;
                    smallest = std::min(smallest, *held); largest = std::max(largest, *held); count++;
                } else if (starts_with(line, "soc-carveout: done ")) {
                    auto a = field(f, "allocs"), b = field(f, "frees"), n = field(f, "fails");
                    terminal = a && b && n && *a == *b && *n == 0;
                }
            }
            if (valid && terminal && count >= 2)
                sdv["carveout"] = obj({{"target_bytes", (unsigned long long)target}, {"min_held_bytes", (unsigned long long)smallest},
                    {"max_held_bytes", (unsigned long long)largest}, {"span_ns", (unsigned long long)(last - first)},
                    {"reports", (unsigned long long)count}, {"source", "soc-carveout.log"}});
        }
        for (const char *name : {"surround-view", "nav-maps", "assistant", "ota-agent", "fleet-sync"}) {
            std::string log;
            std::string file = std::string(name) + ".log";
            if (!sys::read_file(join(dir, file.c_str()), log)) continue;
            for (auto &line : lines_of(log)) {
                auto j = Value::parse(line);
                if (!j || (*j)["service"] != name) continue;
                auto &v = *j;
                if (std::string(name) == "surround-view") {
                    sdv["camera_events"] = v["manoeuvres"];
                    auto n = v["manoeuvres"].as_u64(), ok = v["fmvss_ok"].as_u64();
                    if (n && ok && *ok <= *n) sdv["camera_failures"] = Value((unsigned long long)(*n - *ok));
                    sdv["camera_ttff_max_ms"] = v["ttff_max_ms"];
                } else if (std::string(name) == "nav-maps") {
                    sdv["nav_replans"] = v["replans"]; sdv["nav_cache_hit_percent"] = v["route_hit_percent"];
                } else if (std::string(name) == "assistant") {
                    sdv["assistant_questions"] = v["questions"]; sdv["assistant_failures"] = v["failed"];
                } else if (std::string(name) == "ota-agent") {
                    sdv["ota_segments"] = v["segments"]; sdv["ota_segments_verified"] = v["segments_verified"];
                    auto n = v["segments"].as_u64(), ok = v["segments_verified"].as_u64();
                    if (n && ok && *ok <= *n) sdv["ota_unverified"] = Value((unsigned long long)(*n - *ok));
                } else if (v["periodic"] == true) {
                    sdv["fleet_stops"] = v["stops"]; sdv["fleet_successes"] = v["successful"];
                    auto n = v["stops"].as_u64(), ok = v["successful"].as_u64();
                    if (n && ok && *ok <= *n) sdv["fleet_failures"] = Value((unsigned long long)(*n - *ok));
                }
            }
        }
    }
    auto [platform, target_profile] = platform_of(dir, recs);
    Value out = obj({
        {"session", base_name(dir)},
        {"sdv", sdv},
        {"platform", platform},
        {"target_profile", target_profile},
        {"observed_dry_run", Value(observed_mode)},
        {"ota_ram", ota_ram.value()},
        {"ota_adaptive", ota_adaptive.value()},
        {"peak_used_bytes", opt_u(peak_used)},
        {"mean_used_bytes", known_usage && span && interval_ns && !unobserved_ns
                                ? Value(static_cast<double>(used_byte_ns / span)) : Value()},
        {"peak_noncritical_private_bytes", (unsigned long long)peak_noncritical},
        {"reaction_latency_p50_ns", opt_u(pct(react, 0.5))},
        {"reaction_latency_p99_ns", opt_u(pct(react, 0.99))},
        {"reaction_latency_max_ns", last_u(react)},
        {"reaction_decisions", (unsigned long long)react.size()},
        {"forecast_checks", (unsigned long long)forecast.size()},
        {"forecast_intervened_windows", (unsigned long long)intervened_windows},
        {"forecast_no_recorded_intervention_windows", (unsigned long long)stable_errors.size()},
        {"forecast_no_recorded_intervention_median_bytes", opt_u(pct(stable_errors, 0.5))},
        {"forecast_abs_error_median_bytes", opt_u(pct(abs_err, 0.5))},
        {"forecast_abs_error_p90_bytes", opt_u(pct(abs_err, 0.9))},
        {"forecast_bias_median_bytes", bias},
        {"memgov_lifetimes", (unsigned long long)lifetimes},
        {"memgov_mode", dry_run ? "dry-run (observe only)" : "enforcing"},
        {"duration_ns", (unsigned long long)span},
        {"samples", (unsigned long long)samples.size()},
        {"cluster_frames", items["frames"]},
        {"cluster_frames_lost_to_memory", items["alloc_fail"]},
        {"cluster_frames_late", items["late"]},
        {"cluster_frames_on_time", opt_u(on_time)},
        {"cluster_on_time_percent", Value(frame_pct)},
        {"cluster_counter_source", source},
        {"cluster_stream_frames", streamed["frames"]},
        {"cluster_report_span_ns", items["report_span_ns"]},
        {"min_free_bytes", min_free == UINT64_MAX ? Value() : Value((unsigned long long)min_free)},
        {"time_unobserved_ns", interval_ns ? Value((unsigned long long)unobserved_ns) : Value()},
        {"time_low_ns", (unsigned long long)level_ns[1]},
        {"time_critical_ns", (unsigned long long)level_ns[2]},
        {"peak_private_media_indexer", (unsigned long long)peak_private("media-indexer")},
        {"media_indexer_failed_allocations", (unsigned long long)leak_fails},
        {"leak_frozen_after_ns", opt_u(freeze_after_ns)},
        {"peak_private_ota_update", (unsigned long long)peak_private("ota-update")},
        {"ota_update_failed_allocations", (unsigned long long)ota_fails},
        {"peak_private_nav_cache", (unsigned long long)peak_private("nav-cache")},
        {"nav_cache_drops", (unsigned long long)nav_drops},
        {"nav_cache_released_bytes", (unsigned long long)nav_released},
        {"decisions", (unsigned long long)decisions.size()},
        {"decisions_applied", count([](const Value &d) { return d["applied"] == true; })},
        {"decisions_refused", count([](const Value &d) { return d["rejected"] == true; })},
        {"tier_assignments", count([](const Value &d) { return d["action"] == "tier"; })},
        {"caps", count([](const Value &d) { return d["action"] == "cap"; })},
        {"uncaps", count([](const Value &d) { return d["action"] == "uncap"; })},
        {"terminations", count([](const Value &d) { return d["action"] == "terminate"; })},
        {"level_changes", count([](const Value &d) { return d["action"] == "level"; })},
        {"tier_changes_by_request", count([](const Value &d) { return d["action"] == "class_tier"; })},
        {"decision_latency_p50_ns", opt_u(pct(lat, 0.5))},
        {"decision_latency_p99_ns", opt_u(pct(lat, 0.99))},
        {"decision_latency_max_ns", last_u(lat)},
        {"free_trigger_latency_max_ns", last_u(free_lat)},
        {"memgov_cpu_ns", opt_u(cpu_total)},
        {"memgov_cpu_percent_x1000", cpu_pct},
        {"memgov_private_bytes_max", (unsigned long long)mg_private},
        {"optimizer_cycles", (unsigned long long)opt.size()},
        {"optimizer_median_us", opt_u(pct(opt_us, 0.5))},
        {"optimizer_proposals", (unsigned long long)n_proposals},
        {"optimizer_sent", (unsigned long long)n_sent},
        {"planners", Value(planners)},
        {"peak_private", Value(peak)},
        {"peak_reported_held", Value(held)},
        {"idle_return_bytes", Value(idle_returns)},
        {"failed_allocations", Value(fails)},
        {"caps_by_process", Value(caps_by_process)},
        {"caps_by_class", Value(caps_by_class)},
        {"caps_by_source", Value(caps_by_source)},
        {"control_fallbacks", (unsigned long long)fallbacks},
        {"control_recoveries", (unsigned long long)recoveries},
        {"lease_fallbacks", event_kind("fallback")},
        {"memgov_restarts", (unsigned long long)restarts},
        {"stale_limits_cleared", (unsigned long long)stale_cleared},
        {"total_bytes", opt_u(total_bytes)},
        {"cluster_prealloc_failed", prealloc_failed ? 1 : 0},
    });
    auto e = detail::elastic_summary(dir, recs);
    if (!e) return Result<Value>::err(e.error());
    for (auto &kv : e.value()) out[kv.first] = kv.second;
    return out;
}

static std::string mib(const Value &v) {
    auto b = v.as_u64();
    return b ? sfmt("%.1f MiB (%llu B)", (double)*b / 1048576.0, (unsigned long long)*b) : "-";
}
static std::string secs(const Value &v) {
    auto n = v.as_u64();
    return n ? sfmt("%.1f s", (double)*n / 1e9) : "-";
}
static std::string usecs(const Value &v) {
    auto n = v.as_u64();
    return n ? sfmt("%.0f us", (double)*n / 1e3) : "-";
}
static std::string plain(const Value &v) {
    if (v.is_null()) return "-";
    if (auto s = v.as_str()) return *s;
    return v.dump();
}

bool print_report(const std::vector<std::string> &dirs, bool as_json) {
    Array sums;
    bool ok = true;
    for (auto &d : dirs) {
        auto s = summarize(d);
        if (s) sums.push_back(s.value());
        else {
            sums.push_back(obj({{"session", d}, {"error", s.error()}}));
            ok = false;
        }
    }
    if (as_json) {
        std::cout << Value(sums).pretty() << "\n";
        return ok;
    }
    for (auto &s : sums)
        if (s.get("error")) std::cerr << s["session"].dump() << ": " << s["error"].dump() << "\n";
    using Fmt = std::string (*)(const Value &);
    const std::vector<std::tuple<const char *, const char *, Fmt>> rows = {
        {"Target (detected by mango-identify)", "platform", [](const Value &v) { return plain(v["detected"]); }},
        {"Target profile (requested)", "target_profile", plain},
        {"memgov", "memgov_mode", plain},
        {"Duration", "duration_ns", secs},
        {"Cluster frames attempted", "cluster_frames", plain},
        {"Time in system sampling gaps", "time_unobserved_ns", secs},
        {"Cluster frames on time", "cluster_frames_on_time", plain},
        {"Cluster attempts on time", "cluster_on_time_percent", [](const Value &v) { auto x = v.as_f64(); return x ? sfmt("%.2f%%", *x) : std::string("-"); }},
        {"Cluster counter source", "cluster_counter_source", plain},
        {"Last cluster frame count in stream", "cluster_stream_frames", plain},
        {"Cluster frames lost to memory", "cluster_frames_lost_to_memory", plain},
        {"Cluster frames late (timing)", "cluster_frames_late", plain},
        {"Minimum free RAM", "min_free_bytes", mib},
        {"Peak RAM in use", "peak_used_bytes", mib},
        {"Peak private RAM of normal + background processes", "peak_noncritical_private_bytes", mib},
        {"Time at LOW", "time_low_ns", secs},
        {"Time at CRITICAL", "time_critical_ns", secs},
        {"Leak (media-indexer) peak", "peak_private_media_indexer", mib},
        {"Leak frozen after", "leak_frozen_after_ns", secs},
        {"OTA buffer peak", "peak_private_ota_update", mib},
        {"OTA failed allocations", "ota_update_failed_allocations", plain},
        {"nav-cache peak", "peak_private_nav_cache", mib},
        {"nav-cache cache drops on warning", "nav_cache_drops", plain},
        {"Decisions (applied / refused)", "decisions", plain},
        {"Tier assignments", "tier_assignments", plain},
        {"Caps (freezes)", "caps", plain},
        {"Terminations", "terminations", plain},
        {"Level changes", "level_changes", plain},
        {"Tier changes requested (optimizer)", "tier_changes_by_request", plain},
        {"Decision latency p50", "decision_latency_p50_ns", usecs},
        {"Decision latency p99", "decision_latency_p99_ns", usecs},
        {"Decision latency max", "decision_latency_max_ns", usecs},
        {"Reaction latency (kernel trigger to limit) p50", "reaction_latency_p50_ns", usecs},
        {"Reaction latency p99", "reaction_latency_p99_ns", usecs},
        {"Planner forecast checks (30 s windows)", "forecast_checks", plain},
        {"Forecast windows with possible intervention", "forecast_intervened_windows", plain},
        {"Forecast windows without recorded intervention", "forecast_no_recorded_intervention_windows", plain},
        {"Forecast median error without recorded intervention", "forecast_no_recorded_intervention_median_bytes", mib},
        {"Forecast error of min free, median |err|", "forecast_abs_error_median_bytes", mib},
        {"Forecast error of min free, p90 |err|", "forecast_abs_error_p90_bytes", mib},
        {"Forecast bias, median (+ = optimistic)", "forecast_bias_median_bytes",
         [](const Value &v) { auto b = v.as_i64(); return b ? sfmt("%+.1f MiB", (double)*b / 1048576.0) : std::string("-"); }},
        {"memgov CPU time", "memgov_cpu_ns", [](const Value &v) { auto n = v.as_u64(); return n ? sfmt("%.3f s", (double)*n / 1e9) : std::string("-"); }},
        {"memgov CPU (% of one core)", "memgov_cpu_percent_x1000",
         [](const Value &v) { auto n = v.as_u64(); return n ? sfmt("%.3f%%", (double)*n / 1000.0) : std::string("-"); }},
        {"memgov private memory (max)", "memgov_private_bytes_max", mib},
        {"memgov lifetimes in the recording", "memgov_lifetimes", plain},
        {"Optimizer cycles", "optimizer_cycles", plain},
        {"Optimizer median run", "optimizer_median_us",
         [](const Value &v) { auto n = v.as_u64(); return n ? sfmt("%llu us", (unsigned long long)*n) : std::string("-"); }},
        {"Optimizer proposals (sent)", "optimizer_proposals", plain},
    };
    std::string out = "| Metric |";
    for (auto &s : sums) out += " " + plain(s["session"]) + " |";
    out += "\n|---|";
    for (size_t i = 0; i < sums.size(); i++) out += "---|";
    out += "\n";
    static const char *would[] = {"leak_frozen_after_ns", "tier_assignments", "caps", "terminations", "tier_changes_by_request"};
    for (auto &[label, key, f] : rows) {
        out += std::string("| ") + label + " |";
        for (auto &s : sums) {
            std::string cell = f(s[key]);
            std::string k = key;
            if (k == "decisions") cell = plain(s["decisions"]) + " (" + plain(s["decisions_applied"]) + " / " + plain(s["decisions_refused"]) + ")";
            if (k == "optimizer_proposals") cell = plain(s["optimizer_proposals"]) + " (" + plain(s["optimizer_sent"]) + ")";
            bool is_would = std::any_of(std::begin(would), std::end(would), [&](const char *w) { return k == w; });
            if (is_would && starts_with(s["memgov_mode"].str_or(""), "dry-run") && cell != "0" && cell != "-") cell += " (dry-run: not applied)";
            out += " " + cell + " |";
        }
        out += "\n";
    }
    for (auto &s : sums) {
        if (!s["platform"]["reasons"].is_array()) continue;
        std::vector<std::string> why;
        for (auto &r : s["platform"]["reasons"].items())
            if (auto x = r.as_str()) why.push_back(*x);
        out += "\n" + plain(s["session"]) + " target: " + plain(s["platform"]["detected"]) + " because " + join(why, "; ") + ".\n";
    }
    for (auto &s : sums) {
        if (!s["ota_adaptive"].is_object()) continue;
        const Value &a = s["ota_adaptive"];
        out += "\n" + plain(s["session"]) + " budget-aware OTA verifier: memgov " + plain(a["memgov"]) + ", limit " + mib(a["limit_bytes"]) +
               ", buffer " + mib(a["buffer_bytes"]) + ", private RAM " + mib(a["private_bytes"]) + " (" + a["bytes"].dump() +
               " bytes verified, CRC " + a["crc32"].dump() + ").\n";
    }
    for (auto &s : sums) {
        if (!s["ota_ram"].is_object()) continue;
        const Value &ram = s["ota_ram"];
        out += "\n" + plain(s["session"]) + " OTA private RAM: whole " + mib(ram["whole"]["private_bytes"]) + ", streamed " +
               mib(ram["stream"]["private_bytes"]) + sfmt(", %.2fx (%.2f%% saved).\n", ram["private_factor"].f64_or(0), ram["saved_percent"].f64_or(0));
    }
    std::cout << out;
    return ok;
}

} // namespace mg
