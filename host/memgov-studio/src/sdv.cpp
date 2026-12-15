// `memgov-studio sdv-report <run>... [--json]`: the delivery-van cockpit experiment
// (docs/sdv-experiment.md, scripts\run-sdv.ps1). One column per run: physical memory from memgov's
// samples (free RAM is pages_free; per-process private memory is wired on QNX, so it is physical),
// the service each workload delivered (from its own log), and what memgov did (its events).
// Every run also gets `timeline.csv` (exact bytes and nanoseconds, one row per memgov sample) and
// `summary.json` in its directory.
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>

#include "commands.hpp"

namespace mg {
namespace sdv {

namespace fs = sys::fs;

static const char *const SERVICES[6] = {"cluster", "surround-view", "nav-maps", "assistant", "ota-agent", "fleet-sync"};
static const double MIB_F = 1048576.0;
// The drive (scripts/target/sdv-drive.sh) and the pressure levels (config/memgov-sdv.conf).
static const double CYCLE_S = 80.0, REVERSE_S = 43.0, PARK_S = 15.0, LOW_PCT = 6.0, CRIT_PCT = 3.0;

// ---------------------------------------------------------------- gzip (RFC 1951/1952)

namespace {

struct Inflate {
    const unsigned char *in;
    size_t len, pos = 0;
    unsigned long bitbuf = 0;
    int bitcnt = 0;
    bool bad = false;
    std::string out;

    struct Huff {
        short count[16], symbol[288];
    };

    int bits(int need) {
        unsigned long val = bitbuf;
        while (bitcnt < need) {
            if (pos >= len) {
                bad = true;
                return 0;
            }
            val |= (unsigned long)in[pos++] << bitcnt;
            bitcnt += 8;
        }
        bitbuf = val >> need;
        bitcnt -= need;
        return (int)(val & ((1UL << need) - 1));
    }
    int decode(const Huff &h) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l <= 15; l++) {
            code |= bits(1);
            int count = h.count[l];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }
    static int build(Huff &h, const short *length, int n) {
        std::fill(h.count, h.count + 16, 0);
        for (int s = 0; s < n; s++) h.count[length[s]]++;
        if (h.count[0] == n) return 0;
        int left = 1;
        for (int l = 1; l <= 15; l++) {
            left = (left << 1) - h.count[l];
            if (left < 0) return left;
        }
        short offs[16];
        offs[1] = 0;
        for (int l = 1; l < 15; l++) offs[l + 1] = (short)(offs[l] + h.count[l]);
        for (int s = 0; s < n; s++)
            if (length[s]) h.symbol[offs[length[s]]++] = (short)s;
        return left;
    }
    bool stored() {
        bitbuf = 0;
        bitcnt = 0;
        if (pos + 4 > len) return false;
        unsigned n = in[pos] | in[pos + 1] << 8, nc = in[pos + 2] | in[pos + 3] << 8;
        pos += 4;
        if (n != (~nc & 0xffff) || pos + n > len) return false;
        out.append((const char *)in + pos, n);
        pos += n;
        return true;
    }
    bool codes(const Huff &lc, const Huff &dc) {
        static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                        8193, 12289, 16385, 24577};
        static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        while (true) {
            int sym = decode(lc);
            if (sym < 0 || bad) return false;
            if (sym < 256) out.push_back((char)sym);
            else if (sym == 256) return true;
            else {
                sym -= 257;
                if (sym >= 29) return false;
                int n = lbase[sym] + bits(lext[sym]);
                int d = decode(dc);
                if (d < 0 || d >= 30) return false;
                size_t dist = (size_t)(dbase[d] + bits(dext[d]));
                if (bad || dist > out.size()) return false;
                for (int i = 0; i < n; i++) out.push_back(out[out.size() - dist]);
            }
        }
    }
    bool fixed() {
        static Huff lc, dc;
        static bool ready = false;
        if (!ready) {
            short l[288];
            for (int s = 0; s < 288; s++) l[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
            build(lc, l, 288);
            for (int s = 0; s < 30; s++) l[s] = 5;
            build(dc, l, 30);
            ready = true;
        }
        return codes(lc, dc);
    }
    bool dynamic() {
        static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        short lengths[320];
        int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
        if (bad || nlen > 286 || ndist > 30) return false;
        int i = 0;
        for (; i < ncode; i++) lengths[order[i]] = (short)bits(3);
        for (; i < 19; i++) lengths[order[i]] = 0;
        Huff lc, dc;
        if (build(lc, lengths, 19) != 0) return false;
        for (i = 0; i < nlen + ndist;) {
            int sym = decode(lc);
            if (sym < 0 || bad) return false;
            if (sym < 16) lengths[i++] = (short)sym;
            else {
                short l = 0;
                int rep;
                if (sym == 16) {
                    if (i == 0) return false;
                    l = lengths[i - 1];
                    rep = 3 + bits(2);
                } else rep = sym == 17 ? 3 + bits(3) : 11 + bits(7);
                if (i + rep > nlen + ndist) return false;
                while (rep--) lengths[i++] = l;
            }
        }
        if (lengths[256] == 0) return false;
        int e = build(lc, lengths, nlen);
        if (e < 0 || (e > 0 && nlen != lc.count[0] + lc.count[1])) return false;
        e = build(dc, lengths + nlen, ndist);
        if (e < 0 || (e > 0 && ndist != dc.count[0] + dc.count[1])) return false;
        return codes(lc, dc);
    }
    bool run() {
        int last;
        do {
            last = bits(1);
            int type = bits(2);
            bool ok = type == 0 ? stored() : type == 1 ? fixed() : type == 2 ? dynamic() : false;
            if (!ok || bad) return false;
        } while (!last);
        return true;
    }
};

uint32_t crc32(const std::string &s) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            table[n] = c;
        }
        ready = true;
    }
    uint32_t c = 0xffffffffu;
    for (unsigned char b : s) c = table[(c ^ b) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}

// Every member of a gzip file, checked against its CRC-32 and length.
bool gunzip(const std::string &gz, std::string &out) {
    const unsigned char *p = (const unsigned char *)gz.data();
    size_t n = gz.size(), pos = 0;
    out.clear();
    while (pos < n) {
        if (pos + 10 > n || p[pos] != 0x1f || p[pos + 1] != 0x8b || p[pos + 2] != 8) return false;
        int flags = p[pos + 3];
        pos += 10;
        if (flags & 4) {
            if (pos + 2 > n) return false;
            pos += 2 + (p[pos] | p[pos + 1] << 8);
        }
        for (int f : {8, 16})
            if (flags & f) {
                while (pos < n && p[pos]) pos++;
                pos++;
            }
        if (flags & 2) pos += 2;
        if (pos > n) return false;
        Inflate z{p + pos, n - pos, 0, 0, 0, false, {}};
        if (!z.run()) return false;
        pos += z.pos;
        if (pos + 8 > n) return false;
        uint32_t crc = p[pos] | p[pos + 1] << 8 | p[pos + 2] << 16 | (uint32_t)p[pos + 3] << 24;
        uint32_t size = p[pos + 4] | p[pos + 5] << 8 | p[pos + 6] << 16 | (uint32_t)p[pos + 7] << 24;
        if (crc != crc32(z.out) || size != (uint32_t)z.out.size()) return false;
        pos += 8;
        out += z.out;
    }
    return true;
}

// ---------------------------------------------------------------- the analysis

Value last_json(const std::string &text) {
    auto ls = split(text, '\n');
    for (auto it = ls.rbegin(); it != ls.rend(); ++it)
        if (starts_with(*it, "{")) {
            auto v = Value::parse(*it);
            return v ? *v : Value();
        }
    return Value();
}

std::optional<double> kv(const std::string &line, const std::string &key) {
    for (auto &w : split_ws(line))
        if (starts_with(w, key) && w.size() > key.size() && w[key.size()] == '=')
            if (auto v = parse_f64(w.substr(key.size() + 1))) return v;
    return std::nullopt;
}

std::vector<std::string> lines_of(const std::string &text) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start < text.size()) {
        size_t e = text.find('\n', start);
        if (e == std::string::npos) e = text.size();
        std::string l = text.substr(start, e - start);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
        start = e + 1;
    }
    return out;
}

// nav-maps prints its drive's t0 in its first line: "... t0_ns <ns>, ...".
std::optional<double> drive_t0(const std::string &nav_log) {
    auto ls = lines_of(nav_log);
    if (ls.empty()) return std::nullopt;
    auto w = split_ws(replace_all(ls[0], ",", " "));
    for (size_t i = 0; i < w.size(); i++)
        if (w[i] == "t0_ns") return i + 1 < w.size() ? parse_f64(w[i + 1]) : std::nullopt;
    return std::nullopt;
}

double rem_euclid(double a, double b) {
    double r = std::fmod(a, b);
    return r < 0.0 ? r + std::fabs(b) : r;
}

struct Sample {
    double t;  // s since the drive's t0
    uint64_t free;
    uint64_t carve;                  // soc-carveout's private memory (the lab instrument)
    std::array<uint64_t, 6> priv{};  // per service (fleet-sync: every instance)
    uint64_t memgov_cpu_ns, memgov_private;
};

void per_process(const Value &v, std::array<uint64_t, 6> &p, uint64_t &carve) {
    for (auto &pr : v["procs"].items()) {
        for (size_t k = 0; k < 6; k++)
            if (pr["name"] == SERVICES[k]) {
                p[k] += pr["private"].u64_or(0);
                break;
            }
        if (pr["name"] == "soc-carveout") carve += pr["private"].u64_or(0);
    }
}

// Time-weighted integral of f over the samples inside [0, end): each sample holds until the next
// (at most 2 s, so a gap in the stream is not filled in).
double integrate(const std::vector<Sample> &s, double end, const std::function<double(const Sample &)> &f) {
    double acc = 0.0;
    for (size_t i = 0; i < s.size(); i++) {
        double next = std::min(i + 1 < s.size() ? s[i + 1].t : end, end);
        acc += f(s[i]) * std::clamp(next - s[i].t, 0.0, 2.0);
    }
    return acc;
}

Result<std::string> read_stream(const fs::path &dir) {
    std::string text;
    fs::path plain = dir / "stream.ndjson", gz = dir / "stream.ndjson.gz";
    std::error_code ec;
    if (fs::exists(plain, ec)) {
        if (sys::read_file(plain, text)) return text;
        return Result<std::string>::err(sys::path_str(plain) + ": cannot read");
    }
    if (fs::exists(gz, ec)) {
        std::string raw;
        if (sys::read_file(gz, raw) && gunzip(raw, text)) return text;
        return Result<std::string>::err(sys::path_str(gz) + ": cannot decompress");
    }
    return Result<std::string>::err(sys::path_str(dir) + ": neither stream.ndjson nor stream.ndjson.gz found");
}

Value mib_or_null(const Value &v) {
    auto x = v.as_f64();
    return x ? Value(*x / MIB_F) : Value();
}

} // namespace

Result<Value> analyse(const fs::path &dir) {
    using R = Result<Value>;
    auto read = [&](const std::string &p) -> Result<std::string> {
        std::string t;
        if (sys::read_file(dir / fs::u8path(p), t)) return t;
        return Result<std::string>::err(sys::path_str(dir / fs::u8path(p)) + ": cannot read");
    };
    auto meta_text = read("meta.json");
    if (!meta_text) return R::err(meta_text.error());
    std::string e;
    auto meta_v = Value::parse(meta_text.value(), &e);
    if (!meta_v) return R::err(e);
    const Value &meta = *meta_v;
    double cycles = meta["cycles"].f64_or(6.0), end = cycles * CYCLE_S;
    auto nav_r = read("workloads/nav-maps.log");
    if (!nav_r) return R::err(nav_r.error());
    const std::string &nav_log = nav_r.value();
    auto t0o = drive_t0(nav_log);
    if (!t0o) return R::err("nav-maps.log: no t0_ns");
    double t0 = *t0o;

    // ---- memgov's samples and events
    auto stream = read_stream(dir);
    if (!stream) return R::err(stream.error());
    std::vector<Sample> samples;
    uint64_t total = meta["total_bytes"].u64_or(0);
    std::map<std::string, uint64_t> kinds, asked, freeze_targets;
    Array grants, rule_events, proactive, freeze_detail;
    uint64_t denied = 0, freezes = 0;
    // memgov's level decisions (exact: decided on the free-memory trigger, not on the 2 Hz samples)
    struct Lv {
        double t;
        std::string level;
        uint64_t free;
    };
    std::vector<Lv> levels;
    for (auto &line : lines_of(stream.value())) {
        auto pv = Value::parse(line);
        if (!pv) continue;
        const Value &v = *pv;
        double t = (v["t_ns"].f64_or(0.0) - t0) / 1e9;
        const Value &type = v["type"];
        if (type == "sample") {
            if (t < 0.0 || t >= end) continue;
            total = v["total"].u64_or(total);
            Sample s{t, v["free"].u64_or(0), 0, {}, v["memgov"]["cpu_ns"].u64_or(0), v["memgov"]["private"].u64_or(0)};
            per_process(v, s.priv, s.carve);
            samples.push_back(s);
        } else if (type == "decision") {
            if (t < 0.0 || t >= end) continue;
            std::string action = v["action"].str_or(""), reason = v["reason"].str_or("");
            if (action == "level") {
                uint64_t free = 0;
                if (starts_with(reason, "free ")) {
                    auto w = split_ws(reason.substr(5));
                    if (!w.empty()) free = parse_u64(w[0]).value_or(0);
                }
                levels.push_back({t, v["new"].str_or(""), free});
            } else if (action == "cap" && contains(reason, "frozen at current usage")) {
                freezes++;
                freeze_targets[v["name"].str_or("")]++;
                freeze_detail.push_back(obj({{"t_s", t}, {"name", v["name"]}, {"event", "frozen"}, {"cap_bytes", v["new"]}}));
            } else if ((action == "cap" || action == "uncap") && contains(reason, "released after")) {
                std::optional<uint64_t> ms;
                auto w = split_ws(reason.substr(reason.find("released after ") + 15));
                if (!w.empty()) ms = parse_u64(w[0]);
                freeze_detail.push_back(obj({{"t_s", t}, {"name", v["name"]}, {"event", "released"}, {"frozen_ms", Value(ms)}}));
            }
        } else if (type == "event") {
            if (t < 0.0 || t >= end + 30.0) continue;
            std::string kind = v["kind"].str_or(""), name = v["name"].str_or("");
            kinds[kind]++;
            if (kind == "grant")
                grants.push_back(obj({{"t_s", t}, {"name", name}, {"want", v["want"]}, {"granted", v["granted"]}, {"credited", v["credited"]},
                                      {"donors", v["donors"]}, {"wait_ms", v["wait_ms"]}}));
            else if (kind == "grant_denied") denied++;
            else if (kind == "reclaim_request") asked[name] += v["asked"].u64_or(0);
            else if (starts_with(kind, "rule"))
                rule_events.push_back(obj({{"t_s", t}, {"kind", kind}, {"rule", v["rule"]}, {"action", v["action"]}, {"target", v["target"]},
                                           {"mib", v["mib"]}, {"free", v["free"]}, {"level", v["level"]}}));
            else if (kind == "proactive_reclaim")
                proactive.push_back(obj({{"t_s", t}, {"source", v["source"]}, {"want", v["want"]}, {"asked", v["asked"]}, {"credited", v["credited"]},
                                         {"donors", v["donors"]}, {"ms", v["ms"]}}));
        }
    }
    if (samples.empty()) return R::err(sys::path_str(dir) + ": no memgov samples inside the drive");
    double tot = (double)total;
    double span = integrate(samples, end, [](const Sample &) { return 1.0; });
    auto mean = [&](const std::function<double(const Sample &)> &f) { return integrate(samples, end, f) / span; };
    auto work_u = [](const Sample &x) {
        uint64_t s = 0;
        for (auto p : x.priv) s += p;
        return s;
    };
    auto work = [&](const Sample &x) { return (double)work_u(x); };
    double low_line = tot * LOW_PCT / 100.0, crit_line = tot * CRIT_PCT / 100.0;
    uint64_t episodes = 0;
    bool below = false;
    for (auto &x : samples) {
        bool b = (double)x.free < low_line;
        if (b && !below) episodes++;
        below = b;
    }
    // memory a service holds while it is not doing its job: the surround view outside reversing
    // manoeuvres, the assistant outside answers (its log gives when each answer ended and how long
    // it took, model load included)
    auto in_manoeuvre = [](double t) {
        double o = rem_euclid(t, CYCLE_S);
        return o >= REVERSE_S && o < REVERSE_S + PARK_S;
    };
    auto asst_r = read("workloads/assistant.log");
    std::string asst_log = asst_r ? asst_r.value() : "";
    std::vector<std::pair<double, double>> busy;
    for (auto &l : lines_of(asst_log)) {
        if (!starts_with(l, "@@A") || !contains(l, "total_ms=")) continue;
        auto tn = kv(l, "t_ns"), ms = kv(l, "total_ms");
        if (!tn || !ms) continue;
        double te = (*tn - t0) / 1e9;
        busy.push_back({te - *ms / 1000.0, te});
    }
    auto answering = [&](double t) {
        for (auto &[a, b] : busy)
            if (t >= a && t < b) return true;
        return false;
    };
    double sv_idle = integrate(samples, end, [&](const Sample &x) { return in_manoeuvre(x.t) ? 0.0 : (double)x.priv[1]; });
    double asst_idle = integrate(samples, end, [&](const Sample &x) { return answering(x.t) ? 0.0 : (double)x.priv[3]; });
    // time at LOW or worse and at CRITICAL from the level decisions; the level before the first
    // decision is OK (every run starts with free RAM far above the thresholds)
    std::string lvl = "ok";
    double since = 0.0, t_low = 0.0, t_crit = 0.0, ep_start = 0.0;
    uint64_t ep_low = 0, ep_crit = 0, ep_min_free = UINT64_MAX;
    Array episodes_detail;
    auto all_levels = levels;
    all_levels.push_back({end, "end", 0});
    for (auto &[t, nw, free] : all_levels) {
        if (lvl == "low" || lvl == "critical") t_low += t - since;
        if (lvl == "critical") t_crit += t - since;
        if (nw != "end") {
            if (lvl == "ok" && nw != "ok") {
                ep_low++;
                ep_start = t;
                ep_min_free = UINT64_MAX;
            }
            if (nw == "critical" && lvl != "critical") ep_crit++;
            if (nw != "ok" && free > 0) ep_min_free = std::min(ep_min_free, free);
        }
        if ((nw == "ok" || nw == "end") && lvl != "ok")
            episodes_detail.push_back(obj({{"start_s", ep_start}, {"duration_ms", (t - ep_start) * 1000.0}, {"cycle", std::floor(ep_start / CYCLE_S)},
                                           {"offset_s", rem_euclid(ep_start, CYCLE_S)},
                                           {"free_min_bytes", ep_min_free == UINT64_MAX ? Value() : Value((unsigned long long)ep_min_free)}}));
        lvl = nw;
        since = t;
    }
    Object per;
    for (size_t k = 0; k < 6; k++) {
        uint64_t peak = 0;
        for (auto &x : samples) peak = std::max(peak, x.priv[k]);
        per[SERVICES[k]] = obj({{"mean_mib", mean([k](const Sample &x) { return (double)x.priv[k]; }) / MIB_F}, {"peak_mib", (double)peak / MIB_F}});
    }
    const Sample &first = samples.front(), &last = samples.back();
    double memgov_cpu_s = (double)(last.memgov_cpu_ns > first.memgov_cpu_ns ? last.memgov_cpu_ns - first.memgov_cpu_ns : 0) / 1e9;
    uint64_t used_peak = 0, free_min = UINT64_MAX, work_peak = 0, memgov_peak = 0;
    for (auto &x : samples) {
        used_peak = std::max(used_peak, total > x.free ? total - x.free : 0);
        free_min = std::min(free_min, x.free);
        work_peak = std::max(work_peak, work_u(x));
        memgov_peak = std::max(memgov_peak, x.memgov_private);
    }

    // ---- the services' own reports
    auto svc = [&](const std::string &f) {
        auto t = read(f);
        return last_json(t ? t.value() : "");
    };
    Value sv = svc("workloads/surround-view.log"), nav = last_json(nav_log), asst = last_json(asst_log), ota = svc("workloads/ota-agent.log");
    std::vector<Value> fleet;
    for (uint32_t leg = 0; leg < (uint32_t)cycles; leg++) fleet.push_back(svc("workloads/fleet-sync-" + std::to_string(leg) + ".log"));
    auto cl_r = read("workloads/cluster.log");
    std::string cl;
    if (cl_r) {
        auto ls = lines_of(cl_r.value());
        for (auto it = ls.rbegin(); it != ls.rend(); ++it)
            if (starts_with(*it, "cluster: done")) {
                cl = *it;
                break;
            }
    }
    uint64_t uploaded = 0, attempts = 0, mem_errors = 0;
    Array fleet_ms, fleet_crc;
    for (auto &f : fleet) {
        if (f["uploaded"] == true) uploaded++;
        attempts += f["attempts"].u64_or(0);
        mem_errors += f["mem_errors"].u64_or(0);
        fleet_ms.push_back(f["total_ms"]);
        fleet_crc.push_back(f["crc32"]);
    }
    uint64_t wait_max = 0, credited = 0;
    for (auto &g : grants) {
        wait_max = std::max(wait_max, g["wait_ms"].u64_or(0));
        credited += g["credited"].u64_or(0);
    }
    auto reclaimed = [](const Value &s) { return s["reclaim_released_bytes"].u64_or(0) + s["trimmed_bytes"].u64_or(0); };
    Object asked_mib, kinds_o, targets_o;
    for (auto &[k, v] : asked) asked_mib[k] = Value((double)v / MIB_F);
    for (auto &[k, v] : kinds) kinds_o[k] = Value((unsigned long long)v);
    for (auto &[k, v] : freeze_targets) targets_o[k] = Value((unsigned long long)v);
    uint64_t fired = 0, would = 0;
    for (auto &r : rule_events) {
        if (r["kind"] == "rule_fired") fired++;
        if (r["kind"] == "rule_would_fire") would++;
    }
    double pro_asked = 0.0, pro_credited = 0.0;
    for (auto &p : proactive) {
        pro_asked += p["asked"].f64_or(0.0);
        pro_credited += p["credited"].f64_or(0.0);
    }
    Value static_nav;
    if (meta["policy"] == "static") static_nav = meta.get("static_nav_mib") ? *meta.get("static_nav_mib") : Value(1216);

    return obj({
        {"run", meta["run"]},
        {"policy", meta["policy"]},
        {"floor_pct", meta["floor_pct"]},
        {"carveout_mib", meta["carveout_mib"]},
        {"cycles", cycles},
        {"static_nav_mib", static_nav},
        {"total_bytes", (unsigned long long)total},
        {"memory", obj({{"samples", (unsigned long long)samples.size()},
                        {"seconds", span},
                        {"carveout_mean_mib", mean([](const Sample &x) { return (double)x.carve; }) / MIB_F},
                        {"domain_mean_mib", mean([&](const Sample &x) { return tot - (double)x.carve; }) / MIB_F},
                        {"used_mean_mib", mean([&](const Sample &x) { return tot - (double)x.free; }) / MIB_F},
                        {"used_peak_mib", (double)used_peak / MIB_F},
                        {"free_mean_mib", mean([](const Sample &x) { return (double)x.free; }) / MIB_F},
                        {"free_min_mib", (double)free_min / MIB_F},
                        {"workloads_mean_mib", mean(work) / MIB_F},
                        {"workloads_peak_mib", (double)work_peak / MIB_F},
                        {"workloads_gib_s", integrate(samples, end, work) / MIB_F / 1024.0},
                        {"below_low_s", integrate(samples, end, [&](const Sample &x) { return (double)x.free < low_line ? 1.0 : 0.0; })},
                        {"below_critical_s", integrate(samples, end, [&](const Sample &x) { return (double)x.free < crit_line ? 1.0 : 0.0; })},
                        {"samples_below_low_episodes", (unsigned long long)episodes},
                        {"pressure_low_or_worse_s", t_low},
                        {"pressure_critical_s", t_crit},
                        {"pressure_episodes", (unsigned long long)ep_low},
                        {"critical_episodes", (unsigned long long)ep_crit},
                        {"pressure_detail", Value(episodes_detail)},
                        {"surround_view_idle_resident_mib_s", sv_idle / MIB_F},
                        {"assistant_idle_resident_mib_s", asst_idle / MIB_F},
                        {"per_service", Value(per)}})},
        {"surround_view", obj({{"manoeuvres", sv["manoeuvres"]}, {"fmvss_ok", sv["fmvss_ok"]}, {"ttff_ms", sv["ttff_ms"]}, {"ttff_max_ms", sv["ttff_max_ms"]},
                               {"admit_wait_ms", sv["admit_wait_ms"]}, {"alloc_fails", sv["alloc_fails"]}, {"frames", sv["frames"]}, {"late", sv["late"]},
                               {"checksum", sv["checksum"]}})},
        {"nav_maps", obj({{"route_hit_percent", nav["route_hit_percent"]}, {"hit_percent", nav["hit_percent"]}, {"replans", nav["replans"]},
                          {"replan_p50_ms", nav["replan_p50_ms"]}, {"replan_p95_ms", nav["replan_p95_ms"]}, {"replan_max_ms", nav["replan_max_ms"]},
                          {"decode_ms", nav["decode_ms"]}, {"misses", nav["misses"]}, {"accesses", nav["accesses"]}, {"late_frames", nav["late_frames"]},
                          {"mean_cache_mib", mib_or_null(nav["mean_cache_bytes"])}, {"peak_cache_mib", mib_or_null(nav["peak_cache_bytes"])},
                          {"released_on_request_mib", mib_or_null(nav["reclaim_released_bytes"])}, {"trims", nav["trims"]},
                          {"trimmed_mib", mib_or_null(nav["trimmed_bytes"])}, {"alloc_fails", nav["alloc_fails"]}})},
        {"assistant", obj({{"questions", asst["questions"]}, {"cold", asst["cold"]}, {"failed", asst["failed"]}, {"ttft_ms", asst["ttft_ms"]},
                           {"ttft_p50_ms", asst["ttft_p50_ms"]}, {"ttft_max_ms", asst["ttft_max_ms"]}, {"loads", asst["loads"]},
                           {"loaded_seconds", asst["loaded_seconds"]}, {"reclaimed_mib", (double)reclaimed(asst) / MIB_F}, {"checksum", asst["checksum"]}})},
        {"fleet_sync", obj({{"legs", (unsigned long long)fleet.size()}, {"uploaded", (unsigned long long)uploaded}, {"attempts", (unsigned long long)attempts},
                            {"mem_errors", (unsigned long long)mem_errors}, {"total_ms", Value(fleet_ms)}, {"crc32", Value(fleet_crc)}})},
        {"ota_agent", obj({{"staging_mib", ota["staging_mib"]}, {"peak_staged_mib", mib_or_null(ota["peak_staged_bytes"])}, {"written_bytes", ota["written_bytes"]},
                           {"segments", ota["segments"]}, {"stall_ms", ota["stall_ms"]}, {"segment_crc32", ota["segment_crc32"]}})},
        {"cluster", obj({{"frames", Value(kv(cl, "frames"))}, {"missed", Value(kv(cl, "missed"))}, {"late", Value(kv(cl, "late"))},
                         {"alloc_fail", Value(kv(cl, "alloc_fail"))}})},
        {"memgov", obj({{"cpu_s", memgov_cpu_s},
                        {"cpu_percent_of_one_core", 100.0 * memgov_cpu_s / span},
                        {"private_peak_mib", (double)memgov_peak / MIB_F},
                        {"grants", (unsigned long long)grants.size()},
                        {"grants_denied", (unsigned long long)denied},
                        {"grant_wait_ms_max", (unsigned long long)wait_max},
                        {"grant_credited_mib", (double)credited / MIB_F},
                        {"reclaim_asked_mib", Value(asked_mib)},
                        {"background_freezes", (unsigned long long)freezes},
                        {"freeze_targets", Value(targets_o)},
                        {"freeze_detail", Value(freeze_detail)},
                        {"rules_fired", (unsigned long long)fired},
                        {"rules_would_fire", (unsigned long long)would},
                        {"proactive_asked_mib", pro_asked / MIB_F},
                        {"proactive_credited_mib", pro_credited / MIB_F},
                        {"event_kinds", Value(kinds_o)},
                        {"grants_detail", Value(grants)},
                        {"rule_events", Value(rule_events)},
                        {"proactive_detail", Value(proactive)}})},
    });
}

// One row per memgov sample, exact values: nanoseconds since the drive's t0, free bytes, memgov's
// level, each service's private bytes, memgov's CPU ns.
Result<std::string> timeline_csv(const fs::path &dir) {
    std::string nav_log;
    if (!sys::read_file(dir / "workloads" / "nav-maps.log", nav_log)) return Result<std::string>::err("nav-maps.log: cannot read");
    auto t0o = drive_t0(nav_log);
    if (!t0o) return Result<std::string>::err("nav-maps.log: no t0_ns");
    long long t0 = (long long)*t0o;
    std::string out = "t_ns_since_t0,total_bytes,free_bytes,level";
    for (auto s : SERVICES) out += std::string(",") + s + "_private_bytes";
    out += ",soc-carveout_private_bytes,memgov_cpu_ns,memgov_private_bytes\n";
    auto stream = read_stream(dir);
    if (!stream) return Result<std::string>::err(stream.error());
    for (auto &line : lines_of(stream.value())) {
        auto pv = Value::parse(line);
        if (!pv || (*pv)["type"] != "sample") continue;
        const Value &v = *pv;
        long long t = (long long)v["t_ns"].u64_or(0) - t0;
        std::array<uint64_t, 6> p{};
        uint64_t carve = 0;
        per_process(v, p, carve);
        out += sfmt("%lld,%llu,%llu,%s", t, (unsigned long long)v["total"].u64_or(0), (unsigned long long)v["free"].u64_or(0), v["level"].str_or("").c_str());
        for (auto x : p) out += sfmt(",%llu", (unsigned long long)x);
        out += sfmt(",%llu,%llu,%llu\n", (unsigned long long)carve, (unsigned long long)v["memgov"]["cpu_ns"].u64_or(0),
                    (unsigned long long)v["memgov"]["private"].u64_or(0));
    }
    return out;
}

static std::string cell(const Value &v, int d) {
    if (v.is_null()) return "-";
    if (v.is_number()) {
        double x = *v.as_f64();
        return sfmt("%.*f", d, x == 0.0 ? 0.0 : x);
    }
    if (const Array *a = v.as_array()) {
        std::vector<std::string> parts;
        for (auto &x : *a) parts.push_back(cell(x, d));
        return join(parts, " ");
    }
    if (auto s = v.as_str()) return *s;
    std::string t = v.dump();
    while (!t.empty() && t.front() == '"') t.erase(t.begin());
    while (!t.empty() && t.back() == '"') t.pop_back();
    return t;
}

std::string markdown(const std::vector<Value> &rows) {
    struct F {
        const char *label, *ptr;
        int d;
    };
    static const F fields[] = {
        {"policy", "/policy", 0}, {"carve-out MiB", "/carveout_mib", 0}, {"nav floor %", "/floor_pct", 0}, {"static map cache MiB", "/static_nav_mib", 0},
        {"RAM in use, mean MiB", "/memory/used_mean_mib", 0}, {"RAM in use, peak MiB", "/memory/used_peak_mib", 0},
        {"workloads, mean MiB", "/memory/workloads_mean_mib", 0}, {"workloads, peak MiB", "/memory/workloads_peak_mib", 0},
        {"free RAM, min MiB (2 Hz samples)", "/memory/free_min_mib", 0},
        {"pressure episodes (LOW or worse)", "/memory/pressure_episodes", 0}, {"time at LOW or worse, s", "/memory/pressure_low_or_worse_s", 3},
        {"CRITICAL episodes", "/memory/critical_episodes", 0}, {"time at CRITICAL, s", "/memory/pressure_critical_s", 3},
        {"samples below LOW (2 Hz), s", "/memory/below_low_s", 1},
        {"surround view idle-resident MiB·s", "/memory/surround_view_idle_resident_mib_s", 0},
        {"assistant idle-resident MiB·s", "/memory/assistant_idle_resident_mib_s", 0},
        {"nav-maps mean MiB", "/memory/per_service/nav-maps/mean_mib", 0}, {"assistant mean MiB", "/memory/per_service/assistant/mean_mib", 0},
        {"surround-view mean MiB", "/memory/per_service/surround-view/mean_mib", 0}, {"ota-agent peak MiB", "/memory/per_service/ota-agent/peak_mib", 0},
        {"fleet-sync peak MiB", "/memory/per_service/fleet-sync/peak_mib", 0},
        {"surround view FMVSS ok / manoeuvres", "/surround_view/fmvss_ok", 0}, {"manoeuvres", "/surround_view/manoeuvres", 0},
        {"time to first frame, max ms", "/surround_view/ttff_max_ms", 0}, {"surround view admission wait ms", "/surround_view/admit_wait_ms", 0},
        {"nav re-plan tile hits %", "/nav_maps/route_hit_percent", 1}, {"nav re-plan p95 ms", "/nav_maps/replan_p95_ms", 0},
        {"nav decode CPU ms", "/nav_maps/decode_ms", 0}, {"nav released on request MiB", "/nav_maps/released_on_request_mib", 0},
        {"nav trimmed on LOW MiB", "/nav_maps/trimmed_mib", 0},
        {"assistant cold starts / questions", "/assistant/cold", 0}, {"questions", "/assistant/questions", 0},
        {"assistant TTFT max ms", "/assistant/ttft_max_ms", 0}, {"assistant failed", "/assistant/failed", 0},
        {"fleet-sync uploaded / legs", "/fleet_sync/uploaded", 0}, {"legs", "/fleet_sync/legs", 0},
        {"fleet-sync memory errors", "/fleet_sync/mem_errors", 0},
        {"OTA staging peak MiB", "/ota_agent/peak_staged_mib", 0}, {"OTA bytes written", "/ota_agent/written_bytes", 0},
        {"cluster missed frames", "/cluster/missed", 0},
        {"memgov CPU % of one core", "/memgov/cpu_percent_of_one_core", 3}, {"memgov private peak MiB", "/memgov/private_peak_mib", 1},
        {"grants", "/memgov/grants", 0}, {"grants denied", "/memgov/grants_denied", 0}, {"grant wait max ms", "/memgov/grant_wait_ms_max", 0},
        {"reclaim credited to grants MiB", "/memgov/grant_credited_mib", 0}, {"background freezes", "/memgov/background_freezes", 0},
        {"learned rules fired", "/memgov/rules_fired", 0}, {"rules in shadow that would fire", "/memgov/rules_would_fire", 0},
        {"proactive reclaim credited MiB", "/memgov/proactive_credited_mib", 0},
    };
    static const Value null_value;
    std::string s = "| metric |";
    for (auto &r : rows) s += " " + cell(r["run"], 0) + " |";
    s += "\n|---|";
    for (size_t i = 0; i < rows.size(); i++) s += "---:|";
    s += "\n";
    for (auto &f : fields) {
        s += std::string("| ") + f.label + " |";
        for (auto &r : rows) {
            const Value *v = r.pointer(f.ptr);
            s += " " + cell(v ? *v : null_value, f.d) + " |";
        }
        s += "\n";
    }
    return s;
}

int command(const std::vector<std::string> &raw) {
    std::vector<std::string> dirs;
    for (size_t i = 2; i < raw.size(); i++)
        if (!starts_with(raw[i], "--")) dirs.push_back(raw[i]);
    if (dirs.empty()) {
        std::cerr << "usage: memgov-studio sdv-report <run dir>... [--json]\n";
        return 2;
    }
    bool as_json = std::find(raw.begin(), raw.end(), "--json") != raw.end();
    bool no_write = std::find(raw.begin(), raw.end(), "--no-write") != raw.end();
    std::vector<Value> rows;
    bool ok = true;
    for (auto &d : dirs) {
        fs::path p = fs::u8path(d);
        auto v = analyse(p);
        if (!v) {
            std::cerr << "sdv-report: " << v.error() << "\n";
            ok = false;
            continue;
        }
        if (!no_write) {
            sys::write_file(p / "summary.json", v.value().pretty());
            if (auto csv = timeline_csv(p)) sys::write_file(p / "timeline.csv", csv.value());
        }
        rows.push_back(v.value());
    }
    if (as_json) std::cout << Value(Array(rows.begin(), rows.end())).pretty() << "\n";
    else std::cout << markdown(rows);
    return ok ? 0 : 1;
}

bool inflate_raw(const std::string &deflated, std::string &out) {
    Inflate z{(const unsigned char *)deflated.data(), deflated.size(), 0, 0, 0, false, {}};
    if (!z.run()) return false;
    out = std::move(z.out);
    return true;
}

uint32_t crc32_bytes(const std::string &bytes) { return crc32(bytes); }

} // namespace sdv
} // namespace mg
