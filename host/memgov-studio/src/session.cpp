#include "session.hpp"

#include "util.hpp"

namespace mg {

std::string utc_stamp(uint64_t unix_s) {
    int64_t days = (int64_t)(unix_s / 86400);
    uint64_t rem = unix_s % 86400;
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) y++;
    return sfmt("%04lld%02lld%02lld-%02llu%02llu%02llu", (long long)y, (long long)m, (long long)d, (unsigned long long)(rem / 3600),
                (unsigned long long)(rem % 3600 / 60), (unsigned long long)(rem % 60));
}

static std::string safe_name(const std::string &name) {
    std::string out;
    for (unsigned char c : name) {
        if (c >= 0x80) {
            // one '-' per UTF-8 character, like Rust's chars()
            if ((c & 0xC0) != 0x80) out += '-';
            continue;
        }
        out += (isalnum(c) || c == '-' || c == '_') ? (char)c : '-';
    }
    return out;
}

static uint64_t u(const Value &v, const char *k) { return v[k].u64_or(0); }

static std::string csv_field(const std::string &s) {
    if (contains(s, ",") || contains(s, "\"")) return "\"" + replace_all(s, "\"", "\"\"") + "\"";
    return s;
}

std::unique_ptr<Recorder> Recorder::create(const sys::fs::path &base, const std::string &name, const Value &meta, std::string *error) {
    std::unique_ptr<Recorder> r(new Recorder());
    r->dir = base / sys::fs::u8path(utc_stamp(sys::now_unix()) + "-" + safe_name(name));
    std::error_code ec;
    sys::fs::create_directories(r->dir, ec);
    if (ec) {
        if (error) *error = ec.message();
        return nullptr;
    }
    if (!sys::write_file(r->dir / "meta.json", meta.pretty())) {
        if (error) *error = "cannot write meta.json";
        return nullptr;
    }
    r->system_.open(r->dir / "system.csv", std::ios::binary);
    r->processes_.open(r->dir / "processes.csv", std::ios::binary);
    r->stream_.open(r->dir / "stream.ndjson", std::ios::binary);
    if (!r->system_ || !r->processes_ || !r->stream_) {
        if (error) *error = "cannot create the session files";
        return nullptr;
    }
    r->system_ << "t_ns,seq,total_bytes,free_bytes,level,dry_run,tier_normal,tier_background,memgov_cpu_ns,memgov_private_bytes\n";
    r->processes_ << "t_ns,seq,pid,name,class,private_bytes,cap_bytes,tier,leak,protected\n";
    return r;
}

bool Recorder::write(const std::string &line, const Value &v) {
    size_t end = line.find_last_not_of(" \t\r\n");
    stream_ << (end == std::string::npos ? std::string() : line.substr(0, end + 1)) << "\n";
    stream_.flush();
    records_++;
    uint64_t t = u(v, "t_ns");
    if (t > 0) {
        if (first_t_ns_ == 0) first_t_ns_ = t;
        last_t_ns_ = std::max(last_t_ns_, t);
    }
    if (v["type"] == "decision") decisions_++;
    else if (v["type"] == "sample") {
        samples_++;
        uint64_t seq = u(v, "seq");
        const Value *tiers = v.get("tiers"), *mgv = v.get("memgov");
        auto b = v["dry_run"].as_bool();
        system_ << sfmt("%llu,%llu,%llu,%llu,%s,%d,%llu,%llu,%llu,%llu\n", (unsigned long long)t, (unsigned long long)seq,
                        (unsigned long long)u(v, "total"), (unsigned long long)u(v, "free"), v["level"].str_or("").c_str(), b ? (int)*b : 0,
                        (unsigned long long)(tiers ? u(*tiers, "normal") : 0), (unsigned long long)(tiers ? u(*tiers, "background") : 0),
                        (unsigned long long)(mgv ? u(*mgv, "cpu_ns") : 0), (unsigned long long)(mgv ? u(*mgv, "private") : 0));
        for (auto &p : v["procs"].items())
            processes_ << sfmt("%llu,%llu,%lld,%s,%s,%llu,%llu,%llu,%lld,%lld\n", (unsigned long long)t, (unsigned long long)seq,
                               (long long)p["pid"].i64_or(0), csv_field(p["name"].str_or("")).c_str(), p["class"].str_or("").c_str(),
                               (unsigned long long)u(p, "private"), (unsigned long long)u(p, "cap"), (unsigned long long)u(p, "tier"),
                               (long long)p["leak"].i64_or(0), (long long)p["protected"].i64_or(0));
    }
    return (bool)stream_ && (bool)system_ && (bool)processes_;
}

bool Recorder::finish(const Value &extra) {
    system_.flush();
    processes_.flush();
    stream_.flush();
    Value summary = obj({{"records", (unsigned long long)records_}, {"samples", (unsigned long long)samples_},
                         {"decisions", (unsigned long long)decisions_}, {"first_t_ns", (unsigned long long)first_t_ns_},
                         {"last_t_ns", (unsigned long long)last_t_ns_},
                         {"duration_ns", (unsigned long long)(last_t_ns_ > first_t_ns_ ? last_t_ns_ - first_t_ns_ : 0)},
                         {"ended_utc", utc_stamp(sys::now_unix())}, {"extra", extra}});
    return sys::write_file(dir / "summary.json", summary.pretty());
}

bool read_stream(const std::string &path, std::vector<std::string> &lines, std::string *error) {
    sys::fs::path p = sys::fs::u8path(path);
    std::error_code ec;
    if (sys::fs::is_directory(p, ec)) p /= "stream.ndjson";
    std::string data;
    if (!sys::read_file(p, data)) {
        if (error) *error = "cannot read " + sys::path_str(p);
        return false;
    }
    size_t start = 0;
    while (start < data.size()) {
        size_t nl = data.find('\n', start);
        std::string line = data.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        start = nl == std::string::npos ? data.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t a = line.find_first_not_of(" \t\r\n");
        if (a != std::string::npos && line[a] == '{') lines.push_back(std::move(line));
    }
    return true;
}

static constexpr size_t MAX_RECORDS = 200000;
static constexpr size_t MAX_SAMPLES = 360;  // 3 minutes at 2 Hz, enough for the optimizer window

void Store::push(const std::string &line, const Value &v) {
    if (v["type"] == "sample") {
        samples.push_back(v);
        if (samples.size() > MAX_SAMPLES) samples.pop_front();
    } else if (v["type"] == "hello") hello = v;
    else if (v["type"] == "event" && v["kind"] == "start") start_event = v;
    size_t end = line.find_last_not_of(" \t\r\n");
    records_.push_back(end == std::string::npos ? std::string() : line.substr(0, end + 1));
    if (records_.size() > MAX_RECORDS) {
        records_.pop_front();
        base_++;
    }
}

std::vector<std::string> Store::after(size_t after, size_t limit, size_t &next) const {
    size_t start = std::max(after, base_);
    size_t end = std::min(base_ + records_.size(), start + limit);
    std::vector<std::string> out;
    for (size_t i = start; i < end; i++) out.push_back(records_[i - base_]);
    next = end;
    return out;
}

uint64_t Store::latest_t_ns() const { return samples.empty() ? 0 : samples.back()["t_ns"].u64_or(0); }

std::vector<const Value *> Store::sample_ptrs() const {
    std::vector<const Value *> v;
    for (auto &s : samples) v.push_back(&s);
    return v;
}

} // namespace mg
