// Small helpers shared by the studio's modules.
#pragma once
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mg {

// printf into a std::string.
#ifdef __MINGW32__
#define MG_PRINTF gnu_printf  // with __USE_MINGW_ANSI_STDIO: C99 formats (%zu, %lld)
#else
#define MG_PRINTF printf
#endif
inline std::string sfmt(const char *fmt, ...) __attribute__((format(MG_PRINTF, 1, 2)));
inline std::string sfmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char small[512];
    va_list ap2;
    va_copy(ap2, ap);
    int n = std::vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    std::string out;
    if (n < (int)sizeof small) {
        out.assign(small, n < 0 ? 0 : (size_t)n);
    } else {
        out.resize((size_t)n + 1);
        std::vsnprintf(&out[0], out.size(), fmt, ap2);
        out.resize((size_t)n);
    }
    va_end(ap2);
    return out;
}

// A value or an error message (Rust's Result<T, String>).
template <class T> class Result {
public:
    Result(T v) : v_(std::move(v)) {}
    static Result err(std::string e) { Result r; r.e_ = std::move(e); return r; }
    bool ok() const { return v_.has_value(); }
    explicit operator bool() const { return ok(); }
    T &value() { return *v_; }
    const T &value() const { return *v_; }
    T *operator->() { return &*v_; }
    const std::string &error() const { return e_; }

private:
    Result() = default;
    std::optional<T> v_;
    std::string e_;
};

struct Unit {};
using Status = Result<Unit>;
inline Status ok_status() { return Status(Unit{}); }

inline std::vector<std::string> split_ws(const std::string &s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) i++;
        size_t j = i;
        while (j < s.size() && !(s[j] == ' ' || s[j] == '\t' || s[j] == '\n' || s[j] == '\r')) j++;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

inline std::vector<std::string> split(const std::string &s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t p = s.find(sep, start);
        out.push_back(s.substr(start, p == std::string::npos ? std::string::npos : p - start));
        if (p == std::string::npos) return out;
        start = p + 1;
    }
}

inline std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

inline bool starts_with(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }
inline bool ends_with(const std::string &s, const std::string &p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}
inline bool contains(const std::string &s, const std::string &p) { return s.find(p) != std::string::npos; }

inline std::string join(const std::vector<std::string> &v, const std::string &sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

inline std::string replace_all(std::string s, const std::string &from, const std::string &to) {
    if (from.empty()) return s;
    size_t p = 0;
    while ((p = s.find(from, p)) != std::string::npos) {
        s.replace(p, from.size(), to);
        p += to.size();
    }
    return s;
}

// Parses the whole string as an integer or float, as Rust's str::parse.
std::optional<uint64_t> parse_u64(const std::string &s);
std::optional<int64_t> parse_i64(const std::string &s);
std::optional<double> parse_f64(const std::string &s);
// Rust's Display of an f64: the shortest text that reads back, never in exponent form ("5", "2.5").
std::string fmt_display(double v);

} // namespace mg
