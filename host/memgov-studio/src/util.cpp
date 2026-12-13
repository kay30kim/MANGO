#include "util.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>

namespace mg {

std::optional<uint64_t> parse_u64(const std::string &s) {
    const char *b = s.data(), *e = s.data() + s.size();
    if (b < e && *b == '+') b++;
    if (b == e) return std::nullopt;
    uint64_t v;
    auto r = std::from_chars(b, e, v);
    if (r.ec != std::errc() || r.ptr != e) return std::nullopt;
    return v;
}

std::optional<int64_t> parse_i64(const std::string &s) {
    const char *b = s.data(), *e = s.data() + s.size();
    if (b < e && *b == '+') b++;
    if (b == e) return std::nullopt;
    int64_t v;
    auto r = std::from_chars(b, e, v);
    if (r.ec != std::errc() || r.ptr != e) return std::nullopt;
    return v;
}

std::optional<double> parse_f64(const std::string &s) {
    if (s.empty() || s[0] == ' ' || s[0] == '\t' || s[0] == '\n') return std::nullopt;
    char *end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    if (!end || *end != '\0' || end == s.c_str()) return std::nullopt;
    return v;
}

} // namespace mg

namespace mg {

std::string fmt_display(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "inf" : "-inf";
    char buf[400];
    auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::fixed);
    return std::string(buf, r.ptr);
}

} // namespace mg
