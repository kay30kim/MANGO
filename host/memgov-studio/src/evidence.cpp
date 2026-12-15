// `mango-host verify-evidence <campaign.zip|dir>`: replays an archived multi-application
// benchmark campaign (docs/evidence/multi-benchmark) without a VM, an API call or extracting the ZIP.
// It checks the SHA256SUMS manifest when there is one, rebuilds the planned jobs, recomputes every
// completed job's application metrics (from the workload logs) and memory metrics (from the raw
// telemetry), checks the API accounting and reproduces report.json exactly. The campaigns were
// recorded by a Python harness, so the arithmetic is Python's: builtins.sum() is a compensated
// (Neumaier) sum and statistics.mean() is the exact rational mean rounded once.
// Exit 0 means the retained evidence agrees, including an honest incomplete campaign. It does not
// mean the campaign passed or that the AI improved anything.
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <set>
#include <stdexcept>

#include "commands.hpp"

namespace mg {
namespace evidence {

namespace fs = sys::fs;

namespace {

struct Bad : std::runtime_error {
    using std::runtime_error::runtime_error;
};
void require(bool ok, const std::string &why) {
    if (!ok) throw Bad(why);
}

const char *const APPS[3] = {"safety-ui", "nav-cache", "media-cache"};
const char *const CLASSES[3] = {"critical", "normal", "background"};
const char *const PROFILES[3] = {"steady", "burst", "pressure"};
const double MIB = 1048576.0;

// ---------------------------------------------------------------- Python semantics on JSON values

const Value &at(const Value &v, const char *k) {
    const Value *p = v.is_object() ? v.get(k) : nullptr;
    if (!p) throw Bad(std::string("missing field '") + k + "'");
    return *p;
}
const Array &list(const Value &v) {
    if (!v.is_array()) throw Bad("expected a list");
    return *v.as_array();
}
const Object &dict(const Value &v) {
    if (!v.is_object()) throw Bad("expected an object");
    return *v.as_object();
}
// d.get(k, default)
const Value &get(const Value &v, const char *k) {
    static const Value none;
    const Value *p = v.is_object() ? v.get(k) : nullptr;
    return p ? *p : none;
}
bool truthy(const Value &v) {
    switch (v.type()) {
    case Value::Type::Null: return false;
    case Value::Type::Bool: return *v.as_bool();
    case Value::Type::UInt:
    case Value::Type::Int:
    case Value::Type::Float: return *v.as_f64() != 0;
    case Value::Type::String: return !v.as_str()->empty();
    default: return v.size() > 0;
    }
}
bool is_num(const Value &v) { return v.is_number() || v.is_bool(); }
bool is_int(const Value &v) { return v.is_u64() || v.type() == Value::Type::Int || v.is_bool(); }
__int128 int_of(const Value &v) {
    if (v.is_bool()) return *v.as_bool();
    if (v.is_u64()) return (__int128)*v.as_u64();
    return *v.as_i64();
}
double num(const Value &v) {
    if (!is_num(v)) throw Bad("expected a number");
    return v.is_bool() ? (*v.as_bool() ? 1.0 : 0.0) : *v.as_f64();
}
// Python's == : 1 == 1.0 == True, dicts by key, lists in order.
bool py_eq(const Value &a, const Value &b) {
    if (is_num(a) && is_num(b)) {
        if (is_int(a) && is_int(b)) return int_of(a) == int_of(b);
        if (!is_int(a) && !is_int(b)) return num(a) == num(b);
        const Value &i = is_int(a) ? a : b, &f = is_int(a) ? b : a;
        double x = num(f);
        return std::isfinite(x) && std::floor(x) == x && std::fabs(x) < 1e38 && (__int128)x == int_of(i);
    }
    if (a.type() != b.type()) return false;
    switch (a.type()) {
    case Value::Type::Null: return true;
    case Value::Type::String: return *a.as_str() == *b.as_str();
    case Value::Type::Array: {
        auto &x = *a.as_array(), &y = *b.as_array();
        if (x.size() != y.size()) return false;
        for (size_t k = 0; k < x.size(); k++)
            if (!py_eq(x[k], y[k])) return false;
        return true;
    }
    case Value::Type::Object: {
        auto &x = *a.as_object(), &y = *b.as_object();
        if (x.size() != y.size()) return false;
        for (auto &[k, v] : x) {
            auto it = y.find(k);
            if (it == y.end() || !py_eq(v, it->second)) return false;
        }
        return true;
    }
    default: return false;
    }
}
bool lt(const Value &a, const Value &b) { return num(a) < num(b); }
std::string text_of(const Value &v) { return v.is_string() ? *v.as_str() : v.dump(); }

// int(s) and float(s) on a workload log field
long long py_int(const std::string &s) {
    long long v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    require(r.ec == std::errc() && r.ptr == s.data() + s.size(), "invalid literal for int(): '" + s + "'");
    return v;
}
double py_float(const std::string &s) {
    double v = 0;
#ifdef __QNX__
    // QNX's libc++ has no floating-point from_chars. strtod accepts a little more (blanks, '+', hex), so those are refused first.
    bool plain = !s.empty() && !isspace((unsigned char)s[0]) && s[0] != '+' && s.find_first_of("xX") == std::string::npos;
    char *end = nullptr;
    if (plain) v = std::strtod(s.c_str(), &end);
    require(plain && end == s.c_str() + s.size(), "could not convert string to float: '" + s + "'");
#else
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    require(r.ec == std::errc() && r.ptr == s.data() + s.size(), "could not convert string to float: '" + s + "'");
#endif
    return v;
}

// builtins.sum(): exact integers until the first float, then Neumaier's compensated sum (CPython >= 3.12).
Value py_sum(const std::vector<Value> &items) {
    bool flt = false;
    __int128 i = 0;
    double hi = 0, lo = 0;
    for (auto &v : items) {
        if (!flt && is_int(v)) {
            i += int_of(v);
            continue;
        }
        double x = num(v);
        if (!flt) {
            flt = true;
            hi = (double)i + x;
            continue;
        }
        double t = hi + x;
        lo += std::fabs(hi) >= std::fabs(x) ? (hi - t) + x : (x - t) + hi;
        hi = t;
    }
    if (!flt) return Value((long long)i);
    return Value(lo != 0 && std::isfinite(lo) ? hi + lo : hi);
}
double fsum(const std::vector<double> &xs) {
    std::vector<Value> v(xs.begin(), xs.end());
    return xs.empty() ? 0.0 : *py_sum(v).as_f64();
}

// statistics.mean(): the exact rational mean, rounded once (half to even) to a double.
double exact_mean(const std::vector<double> &xs) {
    require(!xs.empty(), "mean requires at least one data point");
    constexpr int L = 72;  // 32-bit limbs of a fixed-point number whose unit is 2^-1074
    std::vector<int64_t> acc(L, 0);
    for (double x : xs) {
        require(std::isfinite(x), "mean of a non-finite value");
        if (x == 0) continue;
        int e;
        uint64_t m = (uint64_t)std::ldexp(std::frexp(std::fabs(x), &e), 53);
        int shift = e - 53 + 1074;
        if (shift < 0) {
            m >>= -shift;
            shift = 0;
        }
        int idx = shift / 32, b = shift % 32;
        int64_t sign = x < 0 ? -1 : 1;
        uint64_t v0 = (m & 0xffffffffu) << b, v1 = (m >> 32) << b;
        acc[idx] += sign * (int64_t)(v0 & 0xffffffffu);
        acc[idx + 1] += sign * (int64_t)((v0 >> 32) + (v1 & 0xffffffffu));
        acc[idx + 2] += sign * (int64_t)(v1 >> 32);
    }
    std::vector<uint32_t> mag(L);
    int64_t carry = 0;
    for (int k = 0; k < L; k++) {
        int64_t v = acc[k] + carry;
        int64_t low = v & 0xffffffffLL;
        carry = (v - low) / 4294967296LL;
        mag[k] = (uint32_t)low;
    }
    bool neg = carry < 0;
    if (neg) {  // the limbs hold sum + 2^(32L): negate them
        uint64_t c = 1;
        for (int k = 0; k < L; k++) {
            uint64_t v = (uint64_t)(uint32_t)~mag[k] + c;
            mag[k] = (uint32_t)v;
            c = v >> 32;
        }
    }
    uint64_t n = xs.size(), rem = 0;
    std::vector<uint32_t> q(L);
    for (int k = L - 1; k >= 0; k--) {
        uint64_t cur = rem << 32 | mag[k];
        q[k] = (uint32_t)(cur / n);
        rem = cur % n;
    }
    auto bit = [&](int k) -> uint64_t { return k >= 0 && (q[k / 32] >> (k % 32) & 1); };
    int top = -1;
    for (int k = L - 1; k >= 0 && top < 0; k--)
        if (q[k]) top = k * 32 + 31 - __builtin_clz(q[k]);
    if (top < 0 && rem == 0) return 0.0;
    int r = std::max(top - 52, 0);  // the lowest bit that fits in the 53-bit significand
    uint64_t kept = 0;
    for (int k = top; k >= r; k--) kept = kept << 1 | bit(k);
    int cmp;  // what is dropped, against half a unit in the last place
    if (r > 0) {
        bool rest = rem != 0;
        for (int k = r - 2; k >= 0 && !rest; k--) rest = bit(k);
        cmp = !bit(r - 1) ? -1 : rest ? 1 : 0;
    } else {
        cmp = 2 * rem < n ? -1 : 2 * rem == n ? 0 : 1;
    }
    if (cmp > 0 || (cmp == 0 && (kept & 1))) kept++;
    double v = std::ldexp((double)kept, r - 1074);
    return neg ? -v : v;
}

// str.splitlines() for ASCII text
std::vector<std::string> splitlines(const std::string &s) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t k = 0; k < s.size(); k++) {
        char c = s[k];
        if (c == '\n' || c == '\r' || c == '\v' || c == '\f' || c == '\x1c' || c == '\x1d' || c == '\x1e') {
            out.push_back(s.substr(start, k - start));
            if (c == '\r' && k + 1 < s.size() && s[k + 1] == '\n') k++;
            start = k + 1;
        }
    }
    if (start < s.size()) out.push_back(s.substr(start));
    return out;
}

// ---------------------------------------------------------------- the evidence (a ZIP or a directory)

const std::string &safe_name(const std::string &name) {
    bool ok = !name.empty() && name.find('\\') == std::string::npos && name[0] != '/' && name.find(':') == std::string::npos;
    for (size_t start = 0; ok;) {
        size_t end = name.find('/', start);
        std::string part = name.substr(start, end == std::string::npos ? std::string::npos : end - start);
        ok = !part.empty() && part != "." && part != "..";
        if (end == std::string::npos) break;
        start = end + 1;
    }
    require(ok, "Unsafe artifact path: " + name);
    return name;
}

class Evidence {
public:
    explicit Evidence(const fs::path &path) : root_(path) {
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
            for (auto it = fs::recursive_directory_iterator(path); it != fs::recursive_directory_iterator(); ++it) {
                require(!it->is_symlink(), "Evidence cannot contain symlinks");
                if (it->is_regular_file()) names.insert(safe_name(fs::relative(it->path(), path).generic_string()));
            }
            return;
        }
        zip_ = true;
        require(sys::read_file(path, bytes_), "cannot read " + path.u8string());
        index();
    }

    std::string read(const std::string &name) const {
        safe_name(name);
        require(names.count(name) > 0, "Missing artifact: " + name);
        std::string out;
        if (!zip_) {
            require(sys::read_file(root_ / fs::u8path(name), out), "cannot read " + name);
            return out;
        }
        const Entry &e = entries_.at(name);
        require(!(e.flags & 1), "encrypted ZIP member: " + name);
        size_t data = e.offset + 30;
        require(u32(e.offset) == 0x04034b50, "Bad magic number for file header: " + name);
        data += u16(e.offset + 26) + u16(e.offset + 28);
        require(data + e.csize <= bytes_.size(), "truncated ZIP member: " + name);
        std::string raw = bytes_.substr(data, e.csize);
        if (e.method == 0) out = raw;
        else if (e.method == 8) require(sdv::inflate_raw(raw, out), "invalid deflate data: " + name);
        else throw Bad("unsupported ZIP compression method: " + name);
        require(out.size() == e.usize && sdv::crc32_bytes(out) == e.crc, "Bad CRC-32 for file '" + name + "'");
        return out;
    }
    std::string text(const std::string &name) const {
        std::string s = read(name);
        if (starts_with(s, "\xEF\xBB\xBF")) s.erase(0, 3);
        return s;
    }
    Value json(const std::string &name) const { return parse(text(name), name); }
    static Value parse(const std::string &s, const std::string &what) {
        std::string err;
        auto v = Value::parse(s, &err);
        require(v.has_value(), "invalid JSON in " + what + ": " + err);
        return *v;
    }

    std::string manifest() const {
        if (!names.count("SHA256SUMS")) return "absent; bytes are not checked against a manifest";
        std::vector<std::pair<std::string, std::string>> order;
        std::set<std::string> listed;
        for (auto &line : splitlines(text("SHA256SUMS"))) {
            bool ok = line.size() >= 67 && line[64] == ' ' && line[65] == ' ';
            for (size_t k = 0; ok && k < 64; k++) ok = (line[k] >= '0' && line[k] <= '9') || (line[k] >= 'a' && line[k] <= 'f');
            require(ok, "Malformed SHA256SUMS entry");
            std::string name = line.substr(66);
            safe_name(name);
            require(listed.insert(name).second, "Duplicate manifest entry: " + name);
            order.emplace_back(name, line.substr(0, 64));
        }
        std::set<std::string> files = names;
        files.erase("SHA256SUMS");
        require(listed == files, "Manifest must cover every file except SHA256SUMS");
        for (auto &[name, digest] : order) require(sha256_hex(read(name)) == digest, "SHA-256 mismatch: " + name);
        return "verified " + std::to_string(order.size()) + " files";
    }

    std::set<std::string> names;

private:
    struct Entry {
        uint16_t flags, method;
        uint32_t crc, csize, usize, offset;
    };
    uint32_t u16(size_t o) const {
        require(o + 2 <= bytes_.size(), "truncated ZIP");
        return (uint8_t)bytes_[o] | (uint32_t)(uint8_t)bytes_[o + 1] << 8;
    }
    uint32_t u32(size_t o) const { return u16(o) | u16(o + 2) << 16; }
    // The central directory, from the end-of-central-directory record.
    void index() {
        size_t n = bytes_.size(), eocd = std::string::npos;
        require(n >= 22, "File is not a zip file");
        size_t lowest = n > 22 + 65535 ? n - 22 - 65535 : 0;
        for (size_t k = n - 22 + 1; k-- > lowest;)
            if (u32(k) == 0x06054b50) {
                eocd = k;
                break;
            }
        require(eocd != std::string::npos, "File is not a zip file");
        uint32_t count = u16(eocd + 10), pos = u32(eocd + 16);
        require(count != 0xffff && pos != 0xffffffffu, "ZIP64 archives are not supported");
        size_t files = 0;
        for (uint32_t k = 0; k < count; k++) {
            require(u32(pos) == 0x02014b50, "Bad magic number for central directory");
            Entry e{(uint16_t)u16(pos + 8), (uint16_t)u16(pos + 10), u32(pos + 16), u32(pos + 20), u32(pos + 24), u32(pos + 42)};
            uint32_t nl = u16(pos + 28), xl = u16(pos + 30), cl = u16(pos + 32);
            require(pos + 46 + nl <= n, "truncated ZIP");
            std::string name = bytes_.substr(pos + 46, nl);
            pos += 46 + nl + xl + cl;
            if (!name.empty() && name.back() == '/') continue;  // a directory
            safe_name(name);
            files++;
            names.insert(name);
            entries_[name] = e;
        }
        require(files == names.size(), "Duplicate files in ZIP");
    }

    fs::path root_;
    bool zip_ = false;
    std::string bytes_;
    std::map<std::string, Entry> entries_;
};

// ---------------------------------------------------------------- the plan (multi_benchmark.plan)

Value workload(const std::string &profile, long long seed, long long seconds) {
    bool burst = profile == "burst";
    long long requests = burst ? (long long)((double)seconds / 3.24) * 100 : seconds * 50;
    require(requests >= 1500, "Workload too short");
    Value apps = Value::object();
    const long long blocks[3] = {32, 128, 192};
    for (int k = 0; k < 3; k++)
        apps[APPS[k]] = obj({{"pattern", burst ? "burst" : "steady"}, {"seed", seed + k}, {"requests", requests}, {"keys", blocks[k]},
                             {"bytes", 65536}, {"interval_ms", 20}, {"pool_blocks", blocks[k]}, {"cache_bytes", blocks[k] * 65536},
                             {"health_window", 100}});
    double duration = burst ? (double)requests * .0324 : (double)requests * .02;
    Value pressure;
    if (profile == "pressure")
        pressure = obj({{"pattern", "step"}, {"base_mib", 0}, {"peak_mib", 345}, {"start_s", 20}, {"hold_s", 20},
                        {"seconds", (long long)duration}, {"chunk_mib", 1}, {"cooperative", 0}});
    return obj({{"apps", apps}, {"pressure", pressure}, {"duration_s", duration}, {"control_seconds", duration - 12}});
}

std::vector<Value> plan(const Value &profiles, long long repeats, long long seconds, const Value &soak_seconds, long long seed,
                        const std::vector<std::string> &modes) {
    require(1 <= repeats && repeats <= 10 && 0 <= seed && seed <= 4294967276LL, "Invalid repeat/seed");
    std::set<std::string> seen;
    bool ok = true;
    for (auto &p : list(profiles)) {
        ok = ok && p.is_string() && seen.insert(*p.as_str()).second;
        ok = ok && std::find(std::begin(PROFILES), std::end(PROFILES), *p.as_str()) != std::end(PROFILES);
    }
    require(ok, "Invalid profiles");
    std::vector<Value> jobs;
    char id[160];
    for (auto &p : list(profiles)) {
        const std::string &profile = *p.as_str();
        for (long long r = 0; r < repeats; r++) {
            Value cfg = workload(profile, seed + r, seconds);
            size_t rot = (size_t)r % modes.size();
            for (size_t k = 0; k < modes.size(); k++) {
                const std::string &mode = modes[(rot + k) % modes.size()];
                std::snprintf(id, sizeof id, "%s-%02lld-%s", profile.c_str(), r + 1, mode.c_str());
                jobs.push_back(obj({{"id", id}, {"profile", profile}, {"pair", r + 1}, {"mode", mode}, {"config", cfg}, {"status", "pending"}}));
            }
        }
    }
    if (truthy(soak_seconds)) {
        double s = num(soak_seconds);
        require(60 <= s && s <= 3600, "Invalid soak duration");
        for (auto &mode : modes)
            jobs.push_back(obj({{"id", "soak-01-" + mode}, {"profile", "soak"}, {"pair", 1}, {"mode", mode},
                                {"config", workload("soak", seed, (long long)int_of(soak_seconds))}, {"status", "pending"}}));
    }
    return jobs;
}

// ---------------------------------------------------------------- one job's measurements

// policy_benchmark.fields: every `key=value` (lowercase key, value up to whitespace); the last one wins.
std::map<std::string, std::string> fields(const std::string &line) {
    std::map<std::string, std::string> out;
    auto key0 = [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; };
    auto key1 = [&](char c) { return key0(c) || (c >= '0' && c <= '9'); };
    auto space = [](char c) { return std::isspace((unsigned char)c) || (c >= '\x1c' && c <= '\x1f'); };
    size_t k = 0;
    while (k < line.size()) {
        if (!key0(line[k])) {
            k++;
            continue;
        }
        size_t j = k + 1;
        while (j < line.size() && key1(line[j])) j++;
        if (j + 1 < line.size() && line[j] == '=' && !space(line[j + 1])) {
            size_t v = j + 1;
            while (v < line.size() && !space(line[v])) v++;
            out[line.substr(k, j - k)] = line.substr(j + 1, v - j - 1);
            k = v;
        } else {
            k++;
        }
    }
    return out;
}

// policy_benchmark.workload_summary: one application's service, from its own log.
Value workload_summary(const std::string &log, const Value &expected) {
    auto lines = splitlines(log);
    auto one = [&](const std::string &prefix) {
        std::vector<std::map<std::string, std::string>> found;
        for (auto &l : lines)
            if (starts_with(l, prefix)) found.push_back(fields(l));
        require(found.size() == 1, "Missing/duplicate workload record: " + prefix);
        return found[0];
    };
    std::map<std::string, std::string> summary;
    for (const char *prefix : {"mode=", "sequence_hash=", "elapsed_seconds=", "run_id=", "latency_p99_us=", "pool_hits=", "cache_hits="})
        for (auto &kv : one(prefix)) summary[kv.first] = kv.second;
    auto fin = one("@@CACHE state=complete "), conn = one("memgov_cache updates=");
    auto f = [](const std::map<std::string, std::string> &m, const std::string &k) -> const std::string & {
        auto it = m.find(k);
        if (it == m.end()) throw Bad("missing workload field '" + k + "'");
        return it->second;
    };
    require(f(summary, "mode") == "cache" && f(summary, "status") == "complete", "Incomplete workload");
    for (const char *key : {"seed", "requests", "keys", "bytes", "interval_ms"})
        require(py_eq(Value(py_int(f(summary, key))), at(expected, key)), std::string("Workload option differs: ") + key);
    require(at(expected, "pattern") == f(summary, "pattern"), "Workload pattern differs");
    long long completed = py_int(f(summary, "completed"));
    require(py_eq(Value(completed), at(expected, "requests")) && py_eq(at(expected, "requests"), Value(py_int(f(fin, "completed")))),
            "Incomplete requests");
    require(py_eq(Value(py_int(f(fin, "requested"))), at(expected, "cache_bytes")), "Cache configuration differs");
    require(f(fin, "sequence") == f(summary, "sequence_hash") && f(fin, "checksum") == f(summary, "result_checksum"),
            "Final workload signatures disagree");
    const std::string &hash = f(summary, "sequence_hash");
    require(hash.size() == 16 && hash.find_first_not_of("0123456789abcdef") == std::string::npos, "Invalid sequence hash");
    long long denied = py_int(f(summary, "allocation_failures"));
    Value out = Value::object();
    if (summary.count("recovered_allocations") || summary.count("request_failures")) {
        require(summary.count("recovered_allocations") && summary.count("request_failures"), "Incomplete allocation recovery accounting");
        long long recovered = py_int(f(summary, "recovered_allocations")), failed = py_int(f(summary, "request_failures"));
        require(denied == recovered && recovered >= 0 && failed == 0, "Unrecovered allocation or failed request");
        out["recovered_allocations"] = recovered;
        out["request_failures"] = failed;
    } else {
        // Old logs cannot prove recovery: they keep the strict acceptance they were recorded under.
        require(denied == 0, "Allocation failure without recovery accounting");
    }
    require(py_int(f(summary, "post_cleanup_owned_bytes")) == 0, "Incomplete cleanup");
    if (!(f(conn, "connected") == "1" && f(conn, "disconnects") == "0" && f(fin, "connected") == "1")) {
        std::string detail = "; failure stage not recorded";
        for (auto &l : lines)
            if (starts_with(l, "memgov_cache failure_stage=")) {
                auto fl = fields(l);
                detail = "; stage=" + f(fl, "failure_stage") + ", error=" + f(fl, "error");
                break;
            }
        throw Bad("Workload disconnected from MANGO" + detail);
    }
    for (const char *k : {"elapsed_seconds", "latency_p99_us", "throughput_rps"}) {
        double v = py_float(f(summary, k));
        require(std::isfinite(v) && v > 0, "Missing/invalid measured timing");
        out[k] = v;
    }
    out["completed"] = completed;
    out["sequence_hash"] = hash;
    out["result_checksum"] = f(summary, "result_checksum");
    out["allocation_failures"] = denied;
    out["payload_peak_mib"] = (double)py_int(f(fin, "peak")) / MIB;
    out["cache_capacity_bytes"] = py_int(f(fin, "capacity"));
    out["cache_hit_ratio"] = (double)py_int(f(summary, "cache_hits")) / num(at(expected, "requests"));
    out["reclaimed_bytes"] = py_int(f(conn, "released_bytes"));
    return out;
}

// multi_advisor.members: the three applications, each exactly once with its class, and no other
// unprotected managed process.
bool members(const Value &s, std::array<const Value *, 3> &out) {
    if (!truthy(s)) return false;
    const Array &procs = list(at(s, "procs"));
    for (int k = 0; k < 3; k++) {
        const Value *found = nullptr;
        int count = 0;
        for (auto &p : procs)
            if (at(p, "name") == APPS[k]) {
                found = &p;
                count++;
            }
        if (count != 1) return false;
        const Value &p = *found;
        if (at(p, "class") != CLASSES[k] || !truthy(get(p, "start_ns")) || !truthy(at(p, "pid")) || (k != 0 && truthy(at(p, "protected"))) ||
            (k == 0 && truthy(at(p, "cap"))))
            return false;
        out[k] = &p;
    }
    for (auto &p : procs) {
        const Value &cls = at(p, "class");
        if ((cls == "critical" || cls == "normal" || cls == "background") && !truthy(at(p, "protected")) &&
            std::none_of(std::begin(APPS), std::end(APPS), [&](const char *a) { return at(p, "name") == a; }))
            return false;
    }
    return true;
}

// multi_benchmark.memory_metrics: time-weighted memory over the samples where all three applications live.
Value memory_metrics(const std::vector<Value> &records, double elapsed) {
    struct Row {
        double t, guest, free, free_pct, governor, pressure;
        std::array<double, 3> apps;
        Value mode;
        bool not_ok;
    };
    std::vector<Row> rows;
    std::vector<Value> identity;
    bool have_identity = false;
    for (auto &s : records) {
        if (get(s, "type") != "sample") continue;
        std::array<const Value *, 3> ps{};
        if (!members(s, ps)) continue;  // only the shared interval with all three applications alive
        std::vector<Value> ident{get(s, "governor_start_ns")};
        for (auto p : ps) {
            ident.push_back(at(*p, "pid"));
            ident.push_back(at(*p, "start_ns"));
        }
        bool same = !have_identity || std::equal(ident.begin(), ident.end(), identity.begin(), identity.end(), py_eq);
        require(truthy(ident[0]) && same, "Process/governor identity changed");
        identity = ident;
        have_identity = true;
        const Value &free = at(s, "free"), &total = at(s, "total");
        require(at(s, "dry_run").is_bool() && !*at(s, "dry_run").as_bool() && num(free) >= 0 && num(free) <= num(total), "Invalid memory sample");
        Row r;
        r.t = num(at(s, "t_ns")) / 1e9;
        r.guest = (is_int(total) && is_int(free) ? (double)(int_of(total) - int_of(free)) : num(total) - num(free)) / MIB;
        r.free = num(free) / MIB;
        r.free_pct = (is_int(free) ? (double)(100 * int_of(free)) : 100 * num(free)) / num(total);
        for (int k = 0; k < 3; k++) r.apps[k] = num(at(*ps[k], "private")) / MIB;
        r.mode = get(s, "control").is_object() && get(s, "control").get("mode") ? at(get(s, "control"), "mode") : Value("rules");
        r.not_ok = at(s, "level") != "ok";
        const Value &gov = get(get(s, "memgov"), "private");
        r.governor = (gov.is_null() && !get(s, "memgov").get("private") ? 0.0 : num(gov)) / MIB;
        std::vector<Value> load;
        for (auto &p : list(at(s, "procs")))
            if (at(p, "name") == "pressure-load") load.push_back(at(p, "private"));
        r.pressure = num(py_sum(load)) / MIB;
        rows.push_back(r);
    }
    require(rows.size() >= 6, "Too few shared memory samples");
    std::vector<double> dt;
    for (size_t k = 1; k < rows.size(); k++) dt.push_back(rows[k].t - rows[k - 1].t);
    require(std::all_of(dt.begin(), dt.end(), [](double d) { return 0 < d && d <= 2; }), "Memory sampling gap");
    double duration = rows.back().t - rows.front().t;
    require(.85 <= duration / elapsed && duration / elapsed <= 1.05, "Insufficient memory time coverage");
    auto mean = [&](const std::function<double(const Row &)> &g) {
        std::vector<double> parts;
        for (size_t k = 0; k < dt.size(); k++) parts.push_back((g(rows[k]) + g(rows[k + 1])) / 2 * dt[k]);
        return fsum(parts) / duration;
    };
    auto seconds_where = [&](const std::function<bool(const Row &)> &pred) {
        std::vector<double> parts;
        for (size_t k = 0; k < dt.size(); k++)
            if (pred(rows[k])) parts.push_back(dt[k]);
        return fsum(parts);
    };
    std::vector<double> app_mean;
    Value app_means = Value::object();
    for (int k = 0; k < 3; k++) {
        app_mean.push_back(mean([k](const Row &r) { return r.apps[k]; }));
        app_means[APPS[k]] = app_mean.back();
    }
    double guest_peak = rows[0].guest, private_peak = fsum(std::vector<double>(rows[0].apps.begin(), rows[0].apps.end())), min_free = rows[0].free,
           min_pct = rows[0].free_pct, pressure_peak = rows[0].pressure;
    for (auto &r : rows) {
        guest_peak = std::max(guest_peak, r.guest);
        private_peak = std::max(private_peak, fsum(std::vector<double>(r.apps.begin(), r.apps.end())));
        min_free = std::min(min_free, r.free);
        min_pct = std::min(min_pct, r.free_pct);
        pressure_peak = std::max(pressure_peak, r.pressure);
    }
    Value exposure = Value::object();
    for (const char *m : {"rules", "solver", "advisor"}) exposure[m] = seconds_where([m](const Row &r) { return r.mode == m; });
    return obj({{"guest_used_mean_mib", mean([](const Row &r) { return r.guest; })},
                {"guest_used_peak_mib", guest_peak},
                {"private_mean_mib", fsum(app_mean)},
                {"app_private_mean_mib", app_means},
                {"private_peak_mib", private_peak},
                {"min_free_mib", min_free},
                {"min_free_percent", min_pct},
                {"pressure_private_peak_mib", pressure_peak},
                {"low_or_critical_seconds", seconds_where([](const Row &r) { return r.not_ok; })},
                {"governor_mean_mib", mean([](const Row &r) { return r.governor; })},
                {"observed_seconds", duration},
                {"memory_coverage_fraction", duration / elapsed},
                {"memory_samples", (unsigned long long)rows.size()},
                {"policy_exposure_seconds", exposure}});
}

// policy_benchmark.usage_summary: the API calls one job made, from its per-call reports.
Value usage_summary(const std::vector<Value> &reports, const Value &requests) {
    require((double)reports.size() <= num(requests), "More API reports than requests");
    const char *const keys[3] = {"input_tokens", "output_tokens", "total_tokens"};
    long long known = 0, sums[3] = {0, 0, 0};
    Array response_ms;
    for (auto &r : reports) {
        const Value &u = get(r, "usage");
        bool ok = u.is_object();
        for (auto k : keys) ok = ok && (get(u, k).is_u64() || get(u, k).type() == Value::Type::Int) && int_of(get(u, k)) >= 0;
        if (ok) {
            known++;
            for (int k = 0; k < 3; k++) sums[k] += (long long)int_of(at(u, keys[k]));
        }
        if (is_num(get(r, "elapsed_ms"))) response_ms.push_back(get(r, "elapsed_ms"));
    }
    return obj({{"requests", requests},
                {"reported_requests", (unsigned long long)reports.size()},
                {"usage_known_requests", known},
                {"usage_unknown_requests", (long long)(int_of(requests) - known)},
                {"input_tokens", sums[0]},
                {"output_tokens", sums[1]},
                {"total_tokens", sums[2]},
                {"response_ms", response_ms},
                {"usd", nullptr},
                {"cost_note", "Recorded tokens only; unknown usage is not zero. No price assumed."}});
}

// ---------------------------------------------------------------- the campaign (multi_benchmark.aggregate)

Value describe(const std::vector<Value> &values) {
    std::vector<const Value *> v;
    for (auto &x : values)
        if (!x.is_null()) v.push_back(&x);
    if (v.empty()) return obj({{"n", 0}, {"mean", nullptr}, {"min", nullptr}, {"max", nullptr}});
    std::vector<double> d;
    const Value *lo = v[0], *hi = v[0];
    for (auto p : v) {
        d.push_back(num(*p));
        if (lt(*p, *lo)) lo = p;
        if (lt(*hi, *p)) hi = p;
    }
    return obj({{"n", (unsigned long long)v.size()}, {"mean", exact_mean(d)}, {"min", *lo}, {"max", *hi}});
}

Value change(const Value &value, const Value &reference) {
    if (!truthy(reference)) return Value();
    return Value(100 * (num(value) - num(reference)) / num(reference));
}

struct Cell {
    Value profile, pair;
    std::vector<std::pair<std::string, const Value *>> runs;  // in job order
    const Value *find(const char *mode) const {
        for (auto &r : runs)
            if (r.first == mode) return r.second;
        return nullptr;
    }
    const Value &operator[](const char *mode) const {
        if (auto p = find(mode)) return *p;
        throw Bad(std::string("missing policy '") + mode + "'");
    }
    const Value *find(const std::string &mode) const { return find(mode.c_str()); }
    const Value &operator[](const std::string &mode) const { return (*this)[mode.c_str()]; }
};

const char *compatible(const Cell &cell, const std::vector<std::string> &modes) {
    std::set<std::string> have, want(modes.begin(), modes.end());
    for (auto &r : cell.runs) have.insert(r.first);
    if (have != want || std::any_of(cell.runs.begin(), cell.runs.end(), [](auto &r) { return at(*r.second, "status") != "complete"; }))
        return "missing_or_failed_run";
    const Value &first = cell[modes[0]];
    for (auto &r : cell.runs)
        if (!py_eq(at(*r.second, "config"), at(first, "config")) || !py_eq(at(*r.second, "inputs_sha256"), at(first, "inputs_sha256")))
            return "different_inputs";
    for (auto &r : cell.runs) {
        if (truthy(at(at(*r.second, "stats"), "rollbacks"))) return "control_recovery";
        for (auto app : APPS)
            for (const char *key : {"completed", "sequence_hash", "result_checksum"})
                if (!py_eq(at(at(at(at(*r.second, "metrics"), "apps"), app), key), at(at(at(at(first, "metrics"), "apps"), app), key)))
                    return "different_completed_work";
    }
    return nullptr;
}

Value aggregate(const Value &experiment) {
    std::vector<std::string> modes;
    for (auto &m : list(at(experiment, "modes"))) modes.push_back(text_of(m));
    const Array &jobs = list(at(experiment, "jobs"));
    std::vector<Cell> cells;
    for (auto &j : jobs) {
        Cell *cell = nullptr;
        for (auto &c : cells)
            if (py_eq(c.profile, at(j, "profile")) && py_eq(c.pair, at(j, "pair"))) cell = &c;
        if (!cell) {
            cells.push_back(Cell{at(j, "profile"), at(j, "pair"), {}});
            cell = &cells.back();
        }
        std::string mode = text_of(at(j, "mode"));
        require(!cell->find(mode), "Duplicate policy in group");
        cell->runs.emplace_back(mode, &j);
    }
    std::vector<const Cell *> included;
    Array excluded, comparisons;
    for (auto &cell : cells) {
        if (const char *reason = compatible(cell, modes)) {
            excluded.push_back(obj({{"profile", cell.profile}, {"pair", cell.pair}, {"reason", reason}}));
            continue;
        }
        included.push_back(&cell);
        const char *const pairs[3][2] = {{"solver", "rules"}, {"hybrid", "rules"}, {"hybrid", "solver"}};
        for (auto &mb : pairs) {
            if (!cell.find(mb[0]) || !cell.find(mb[1])) continue;
            const Value &a = at(cell[mb[0]], "metrics"), &b = at(cell[mb[1]], "metrics");
            Value apps = Value::object();
            for (auto n : APPS) {
                const Value &x = at(at(a, "apps"), n), &y = at(at(b, "apps"), n);
                apps[n] = obj({{"p99_change_percent", change(at(x, "latency_p99_us"), at(y, "latency_p99_us"))},
                               {"throughput_change_percent", change(at(x, "throughput_rps"), at(y, "throughput_rps"))}});
            }
            comparisons.push_back(obj({{"profile", cell.profile},
                                       {"pair", cell.pair},
                                       {"candidate", mb[0]},
                                       {"reference", mb[1]},
                                       {"memory_change_percent", change(at(a, "private_mean_mib"), at(b, "private_mean_mib"))},
                                       {"guest_memory_change_percent", change(at(a, "guest_used_mean_mib"), at(b, "guest_used_mean_mib"))},
                                       {"apps", apps}}));
        }
    }
    std::vector<Value> profiles;
    for (auto &j : jobs)
        if (std::none_of(profiles.begin(), profiles.end(), [&](const Value &p) { return py_eq(p, at(j, "profile")); }))
            profiles.push_back(at(j, "profile"));
    Array groups;
    for (auto &profile : profiles) {
        long long expected = 0, inc = 0;
        for (auto &c : cells) expected += py_eq(c.profile, profile);
        for (auto c : included) inc += py_eq(at(*c->runs.front().second, "profile"), profile);
        Array per_mode;
        for (auto &mode : modes) {
            std::vector<const Value *> run;
            for (auto c : included)
                if (py_eq(at((*c)[mode], "profile"), profile)) run.push_back(&(*c)[mode]);
            auto metric = [&](const char *k) {
                std::vector<Value> v;
                for (auto j : run) v.push_back(at(at(*j, "metrics"), k));
                return describe(v);
            };
            Value apps = Value::object();
            for (auto n : APPS) {
                std::vector<Value> p99, thr;
                for (auto j : run) {
                    p99.push_back(at(at(at(at(*j, "metrics"), "apps"), n), "latency_p99_us"));
                    thr.push_back(at(at(at(at(*j, "metrics"), "apps"), n), "throughput_rps"));
                }
                apps[n] = obj({{"p99", describe(p99)}, {"throughput", describe(thr)}});
            }
            per_mode.push_back(obj({{"mode", mode},
                                    {"memory", metric("private_mean_mib")},
                                    {"guest_memory", metric("guest_used_mean_mib")},
                                    {"min_free", metric("min_free_mib")},
                                    {"apps", apps}}));
        }
        groups.push_back(obj({{"profile", profile}, {"expected_pairs", expected}, {"included_pairs", inc}, {"modes", per_mode}}));
    }
    Value api = Value::object();
    for (const char *k : {"requests", "usage_unknown_requests", "input_tokens", "output_tokens", "total_tokens"}) {
        std::vector<Value> v;
        for (auto &j : jobs) v.push_back(get(get(j, "api"), k).is_null() && !get(j, "api").get(k) ? Value(0) : get(get(j, "api"), k));
        api[k] = py_sum(v);
    }
    std::vector<Value> response_ms, confirmed;
    for (auto &j : jobs) {
        if (get(j, "api").get("response_ms"))
            for (auto &t : list(at(at(j, "api"), "response_ms"))) response_ms.push_back(t);
        confirmed.push_back(get(j, "stats").get("ai_confirmed") ? at(at(j, "stats"), "ai_confirmed") : Value(0));
    }
    api["response_ms"] = describe(response_ms);
    Value applied = py_sum(confirmed);
    const Value &limits = at(experiment, "thresholds");
    bool hybrid = std::find(modes.begin(), modes.end(), "hybrid") != modes.end();
    auto field_or_zero = [](const Value &v, const char *k) { return v.is_object() && v.get(k) ? num(at(v, k)) : 0.0; };
    bool screen = !included.empty() && excluded.empty() && hybrid && !truthy(api["usage_unknown_requests"]);
    for (auto c : included) {
        // Work may complete by recycling cache blocks after denied growth, but the AI screen still requires zero raw denials.
        bool clean = true;
        for (auto &r : c->runs)
            for (auto &kv : dict(at(at(*r.second, "metrics"), "apps"))) clean = clean && field_or_zero(kv.second, "allocation_failures") == 0;
        screen &= clean;
        static const Value empty = Value::object();
        const Value &h = c->find("hybrid") ? *c->find("hybrid") : empty;
        screen &= field_or_zero(get(h, "stats"), "ai_confirmed") > 0 && field_or_zero(get(h, "stats"), "ai_trials_completed") > 0;
        screen &= field_or_zero(get(get(h, "metrics"), "policy_exposure_seconds"), "advisor") >= 15;
    }
    for (const auto &comp : comparisons) {
        if (!(comp["candidate"] == "hybrid" && comp["reference"] == "solver")) continue;
        const Value &mem = comp["memory_change_percent"];
        screen &= !mem.is_null() && num(mem) <= -num(at(limits, "memory_reduction_percent"));
        for (auto &kv : dict(comp["apps"])) {
            const Value &p99 = kv.second["p99_change_percent"], &thr = kv.second["throughput_change_percent"];
            screen &= !p99.is_null() && num(p99) <= num(at(limits, "p99_regression_percent"));
            screen &= !thr.is_null() && num(thr) >= -num(at(limits, "throughput_regression_percent"));
        }
    }
    bool repeated = false, enough = true;
    for (const auto &g : groups)
        if (g["profile"] != "soak") {
            repeated = true;
            enough = enough && num(g["included_pairs"]) >= 3;
        }
    screen &= repeated && enough;
    const char *verdict = !hybrid                                                    ? "no_api_comparison"
                          : !excluded.empty() || truthy(api["usage_unknown_requests"]) ? "incomplete_evidence"
                          : !truthy(applied)                                         ? "ai_not_applied"
                          : screen                                                   ? "descriptive_screen_passed"
                                                                                     : "no_consistent_ai_benefit";
    long long complete = 0;
    for (auto &j : jobs) complete += at(j, "status") == "complete";
    return obj({{"status", at(experiment, "status")},
                {"complete_jobs", complete},
                {"expected_jobs", (unsigned long long)jobs.size()},
                {"included_pairs", (unsigned long long)included.size()},
                {"expected_pairs", (unsigned long long)cells.size()},
                {"excluded_pairs", excluded},
                {"groups", groups},
                {"comparisons", comparisons},
                {"api", api},
                {"ai_confirmed", applied},
                {"verdict", verdict},
                {"descriptive_screen_passed", screen},
                {"statistical_superiority_claimed", false},
                {"jobs", at(experiment, "jobs")}});
}

// ---------------------------------------------------------------- the replay

std::string replay(const Evidence &source) {
    std::string manifest = source.manifest();
    Value experiment = source.json("experiment.json"), report = source.json("report.json");
    const Value &status = at(experiment, "status");
    require(status == "complete" || status == "incomplete" || status == "interrupted", "Campaign is not finalized");
    require(py_eq(at(experiment, "thresholds"),
                  obj({{"memory_reduction_percent", 5}, {"p99_regression_percent", 5}, {"throughput_regression_percent", 5}})),
            "Recorded thresholds differ from the repository criteria");
    std::vector<std::string> modes;
    for (auto &m : list(at(experiment, "modes"))) modes.push_back(text_of(m));
    require(modes == std::vector<std::string>{"rules", "solver", "hybrid"} || modes == std::vector<std::string>{"rules", "solver"},
            "Unexpected policy modes");
    const Array &jobs = list(at(experiment, "jobs"));
    require(!jobs.empty(), "Campaign has no planned jobs");
    const Value &first = jobs[0];
    long long seed = (long long)int_of(at(at(at(at(first, "config"), "apps"), APPS[0]), "seed"));
    if (at(first, "profile") != "soak") seed -= (long long)int_of(at(first, "pair")) - 1;
    auto expected = plan(at(experiment, "profiles"), (long long)int_of(at(experiment, "repeats")), (long long)int_of(at(experiment, "seconds")),
                         at(experiment, "soak_seconds"), seed, modes);
    bool same = jobs.size() == expected.size();
    for (size_t k = 0; same && k < jobs.size(); k++)
        for (const char *f : {"id", "profile", "pair", "mode", "config"}) same = same && py_eq(at(jobs[k], f), at(expected[k], f));
    require(same, "Planned jobs, order, or workload configuration changed");
    for (auto &j : jobs) {
        const Value &s = at(j, "status");
        require(s == "complete" || s == "failed" || s == "interrupted" || s == "pending",
                "Campaign contains an unfinished running job or unknown status");
    }
    require(status != "complete" || std::all_of(jobs.begin(), jobs.end(), [](const Value &j) { return at(j, "status") == "complete"; }),
            "Complete campaign contains incomplete jobs");

    int replayed = 0, usage_checked = 0;
    for (auto &job : jobs) {
        const std::string id = text_of(at(job, "id"));
        std::string prefix = safe_name(id) + "/";
        std::vector<std::string> api_files;  // <job>/api-<n>/report.json, sorted
        for (auto &name : source.names) {
            if (!starts_with(name, prefix + "api-")) continue;
            size_t d = prefix.size() + 4, e = name.find_first_not_of("0123456789", d);
            if (e != std::string::npos && e > d && name.compare(e, std::string::npos, "/report.json") == 0) api_files.push_back(name);
        }
        if (job.get("api")) {
            std::vector<Value> reports;
            for (auto &n : api_files) reports.push_back(source.json(n));
            require(py_eq(usage_summary(reports, at(at(job, "api"), "requests")), at(job, "api")), id + ": API accounting differs");
            usage_checked++;
        } else {
            require(api_files.empty(), id + ": API reports lack campaign accounting");
        }
        if (at(job, "status") != "complete") continue;
        require(py_eq(source.json(prefix + "benchmark-result.json"), job), id + ": saved job differs from campaign");
        Value local = source.json(prefix + "report.json");
        bool passed = truthy(at(local, "passed"));
        for (auto &kv : dict(at(local, "checks"))) passed = passed && truthy(kv.second);
        for (auto &kv : dict(at(job, "checks"))) passed = passed && truthy(kv.second);
        require(passed, id + ": complete job has failed checks");
        Value apps = Value::object();
        double elapsed = INFINITY;
        for (auto &[name, config] : dict(at(at(job, "config"), "apps"))) {
            apps[name] = workload_summary(source.text(prefix + name + ".log"), config);
            elapsed = std::min(elapsed, num(apps[name]["elapsed_seconds"]));
        }
        require(py_eq(apps, at(local, "applications_metrics")), id + ": app summaries differ");
        std::vector<Value> records;
        for (auto &line : splitlines(source.text(prefix + "stream.ndjson"))) records.push_back(Evidence::parse(line, prefix + "stream.ndjson"));
        Value memory = memory_metrics(records, elapsed);
        Value metrics = memory;
        metrics["apps"] = apps;
        require(py_eq(metrics, at(job, "metrics")), id + ": measured metrics differ");
        if (at(job, "profile") == "pressure")
            require(num(memory["min_free_percent"]) < 25 && num(memory["pressure_private_peak_mib"]) >= 330, id + ": pressure was not exercised");
        if (at(job, "profile") == "soak")
            for (auto &kv : dict(apps))
                require(num(kv.second["elapsed_seconds"]) >= num(at(experiment, "soak_seconds")) - 1, id + ": soak duration was not reached");
        replayed++;
    }
    require(py_eq(aggregate(experiment), report), "Recomputed aggregate differs from report.json");
    return "Evidence agrees: " + std::to_string(replayed) + " completed jobs replayed; " + std::to_string(usage_checked) +
           " API summaries checked.\nManifest: " + manifest + ".\nCampaign: " + text_of(status) + "; jobs " +
           text_of(at(report, "complete_jobs")) + "/" + text_of(at(report, "expected_jobs")) + "; valid groups " +
           text_of(at(report, "included_pairs")) + "/" + text_of(at(report, "expected_pairs")) + ".\nAI policies confirmed: " +
           text_of(at(report, "ai_confirmed")) + "; verdict: " + text_of(at(report, "verdict")) +
           ".\nScope: recomputed exported app/memory metrics, accounting and comparisons. Recorded control checks and binary "
           "provenance are not independently re-executed; a self-contained hash manifest establishes consistency, not authenticity.\n";
}

} // namespace

double python_mean(const std::vector<double> &values) { return exact_mean(values); }
double python_sum(const std::vector<double> &values) { return fsum(values); }

Result<std::string> verify(const fs::path &path) {
    try {
        Evidence source(path);
        return replay(source);
    } catch (const std::exception &e) {
        return Result<std::string>::err(e.what());
    }
}

int command(const std::vector<std::string> &raw) {
    if (raw.size() != 3 || starts_with(raw[2], "--")) {
        std::cerr << "usage: mango-host verify-evidence <campaign.zip | campaign dir>\n";
        return 2;
    }
    auto r = verify(fs::u8path(raw[2]));
    if (!r) {
        std::cerr << "Evidence verification failed: " << r.error() << "\n";
        return 1;
    }
    std::cout << r.value();
    return 0;
}

} // namespace evidence
} // namespace mg
