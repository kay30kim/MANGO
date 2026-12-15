#include "json.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace mg {

static const Value kNull;
static const Array kEmpty;

std::optional<uint64_t> Value::as_u64() const {
    if (t_ == Type::UInt) return u_;
    return std::nullopt;
}

std::optional<int64_t> Value::as_i64() const {
    if (t_ == Type::Int) return i_;
    if (t_ == Type::UInt && u_ <= (uint64_t)INT64_MAX) return (int64_t)u_;
    return std::nullopt;
}

std::optional<double> Value::as_f64() const {
    switch (t_) {
    case Type::UInt: return (double)u_;
    case Type::Int: return (double)i_;
    case Type::Float: return f_;
    default: return std::nullopt;
    }
}

std::optional<bool> Value::as_bool() const {
    if (t_ == Type::Bool) return b_;
    return std::nullopt;
}

const Array &Value::items() const { return t_ == Type::Array ? a_ : kEmpty; }

const Value &Value::operator[](const std::string &k) const {
    if (t_ != Type::Object) return kNull;
    auto it = o_.find(k);
    return it == o_.end() ? kNull : it->second;
}

const Value &Value::operator[](size_t i) const {
    if (t_ != Type::Array || i >= a_.size()) return kNull;
    return a_[i];
}

Value &Value::operator[](const std::string &k) {
    if (t_ == Type::Null) { t_ = Type::Object; o_.clear(); }
    if (t_ != Type::Object) { static Value sink; sink = Value(); return sink; }
    return o_[k];
}

const Value *Value::get(const std::string &k) const {
    if (t_ != Type::Object) return nullptr;
    auto it = o_.find(k);
    return it == o_.end() ? nullptr : &it->second;
}

const Value *Value::pointer(const std::string &ptr) const {
    if (ptr.empty()) return this;
    if (ptr[0] != '/') return nullptr;
    const Value *cur = this;
    size_t pos = 1;
    while (true) {
        size_t next = ptr.find('/', pos);
        std::string tok = ptr.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
        std::string key;
        for (size_t i = 0; i < tok.size(); i++) {
            if (tok[i] == '~' && i + 1 < tok.size() && (tok[i + 1] == '0' || tok[i + 1] == '1')) {
                key += tok[i + 1] == '0' ? '~' : '/';
                i++;
            } else key += tok[i];
        }
        if (cur->t_ == Type::Object) {
            auto it = cur->o_.find(key);
            if (it == cur->o_.end()) return nullptr;
            cur = &it->second;
        } else if (cur->t_ == Type::Array) {
            if (key.empty() || key.find_first_not_of("0123456789") != std::string::npos || (key.size() > 1 && key[0] == '0')) return nullptr;
            size_t i = std::strtoull(key.c_str(), nullptr, 10);
            if (i >= cur->a_.size()) return nullptr;
            cur = &cur->a_[i];
        } else return nullptr;
        if (next == std::string::npos) return cur;
        pos = next + 1;
    }
}

void Value::push(Value v) {
    if (t_ == Type::Null) { t_ = Type::Array; a_.clear(); }
    if (t_ == Type::Array) a_.push_back(std::move(v));
}

bool Value::operator==(const Value &o) const {
    if (t_ != o.t_) return false;
    switch (t_) {
    case Type::Null: return true;
    case Type::Bool: return b_ == o.b_;
    case Type::UInt: return u_ == o.u_;
    case Type::Int: return i_ == o.i_;
    case Type::Float: return f_ == o.f_;
    case Type::String: return s_ == o.s_;
    case Type::Array: return a_ == o.a_;
    case Type::Object: return o_ == o.o_;
    }
    return false;
}

// ryu's format64 layout over the shortest round-trip digits.
std::string fmt_f64(double v) {
    if (!std::isfinite(v)) return "null";
    if (v == 0.0) return std::signbit(v) ? "-0.0" : "0.0";
    char buf[64];
    auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
    std::string s(buf, r.ptr);
    bool neg = s[0] == '-';
    if (neg) s.erase(0, 1);
    size_t e = s.find('e');
    std::string mant = s.substr(0, e);
    int exp10 = std::atoi(s.c_str() + e + 1);
    std::string digits;
    for (char c : mant)
        if (c != '.') digits += c;
    int length = (int)digits.size();
    int k = exp10 - (length - 1);  // value = digits * 10^k
    int kk = length + k;          // position of the decimal point
    std::string out = neg ? "-" : "";
    if (0 <= k && kk <= 16) {
        out += digits + std::string(k, '0') + ".0";
    } else if (0 < kk && kk <= 16) {
        out += digits.substr(0, kk) + "." + digits.substr(kk);
    } else if (-5 < kk && kk <= 0) {
        out += "0." + std::string(-kk, '0') + digits;
    } else if (length == 1) {
        out += digits + "e" + std::to_string(kk - 1);
    } else {
        out += digits.substr(0, 1) + "." + digits.substr(1) + "e" + std::to_string(kk - 1);
    }
    return out;
}

std::string quote(const std::string &s) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 2);
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 15];
            } else out += (char)c;
        }
    }
    out += '"';
    return out;
}

void Value::write(std::string &out, int indent, int depth) const {
    auto newline = [&](int d) {
        out += '\n';
        out.append((size_t)(indent * d), ' ');
    };
    switch (t_) {
    case Type::Null: out += "null"; break;
    case Type::Bool: out += b_ ? "true" : "false"; break;
    case Type::UInt: out += std::to_string(u_); break;
    case Type::Int: out += std::to_string(i_); break;
    case Type::Float: out += fmt_f64(f_); break;
    case Type::String: out += quote(s_); break;
    case Type::Array:
        out += '[';
        if (!a_.empty()) {
            for (size_t i = 0; i < a_.size(); i++) {
                if (i) out += ',';
                if (indent) newline(depth + 1);
                a_[i].write(out, indent, depth + 1);
            }
            if (indent) newline(depth);
        }
        out += ']';
        break;
    case Type::Object:
        out += '{';
        if (!o_.empty()) {
            bool first = true;
            for (auto &kv : o_) {
                if (!first) out += ',';
                first = false;
                if (indent) newline(depth + 1);
                out += quote(kv.first);
                out += indent ? ": " : ":";
                kv.second.write(out, indent, depth + 1);
            }
            if (indent) newline(depth);
        }
        out += '}';
        break;
    }
}

std::string Value::dump() const {
    std::string out;
    write(out, 0, 0);
    return out;
}

std::string Value::pretty() const {
    std::string out;
    write(out, 2, 0);
    return out;
}

namespace {

struct Parser {
    const char *p, *end;
    std::string err;
    int depth = 0;

    void ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    }
    bool fail(const char *m) {
        if (err.empty()) err = m;
        return false;
    }
    static void utf8(std::string &out, uint32_t cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    }
    bool hex4(uint32_t &v) {
        if (end - p < 4) return fail("truncated \\u escape");
        v = 0;
        for (int i = 0; i < 4; i++) {
            char c = *p++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return fail("invalid \\u escape");
        }
        return true;
    }
    bool string(std::string &out) {
        p++;  // opening quote
        while (true) {
            if (p >= end) return fail("EOF while parsing a string");
            unsigned char c = (unsigned char)*p++;
            if (c == '"') return true;
            if (c < 0x20) return fail("control character in string");
            if (c != '\\') { out += (char)c; continue; }
            if (p >= end) return fail("EOF in escape");
            char e = *p++;
            switch (e) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                uint32_t cp;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00) {
                    uint32_t lo;
                    if (end - p < 6 || p[0] != '\\' || p[1] != 'u') return fail("lone leading surrogate");
                    p += 2;
                    if (!hex4(lo)) return false;
                    if (lo < 0xDC00 || lo > 0xDFFF) return fail("invalid surrogate pair");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) return fail("lone trailing surrogate");
                utf8(out, cp);
                break;
            }
            default: return fail("invalid escape");
            }
        }
    }
    bool number(Value &v) {
        const char *start = p;
        bool neg = false, is_float = false;
        if (*p == '-') { neg = true; p++; }
        if (p >= end || !(*p >= '0' && *p <= '9')) return fail("invalid number");
        if (*p == '0') p++;
        else while (p < end && *p >= '0' && *p <= '9') p++;
        if (p < end && *p == '.') {
            is_float = true;
            p++;
            if (p >= end || !(*p >= '0' && *p <= '9')) return fail("invalid number");
            while (p < end && *p >= '0' && *p <= '9') p++;
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            is_float = true;
            p++;
            if (p < end && (*p == '+' || *p == '-')) p++;
            if (p >= end || !(*p >= '0' && *p <= '9')) return fail("invalid number");
            while (p < end && *p >= '0' && *p <= '9') p++;
        }
        std::string text(start, p);
        if (!is_float) {
            if (!neg) {
                uint64_t u;
                auto r = std::from_chars(text.data(), text.data() + text.size(), u);
                if (r.ec == std::errc() && r.ptr == text.data() + text.size()) { v = Value((unsigned long long)u); return true; }
            } else {
                int64_t i;
                auto r = std::from_chars(text.data(), text.data() + text.size(), i);
                if (r.ec == std::errc() && r.ptr == text.data() + text.size()) { v = Value((long long)i); return true; }
            }
        }
        double d = std::strtod(text.c_str(), nullptr);
        if (!std::isfinite(d)) return fail("number out of range");
        v = Value(d);
        return true;
    }
    bool literal(const char *word) {
        size_t n = std::strlen(word);
        if ((size_t)(end - p) < n || std::memcmp(p, word, n) != 0) return fail("expected value");
        p += n;
        return true;
    }
    bool value(Value &v) {
        ws();
        if (p >= end) return fail("EOF while parsing a value");
        if (++depth > 128) return fail("recursion limit exceeded");
        bool ok = true;
        switch (*p) {
        case 'n': ok = literal("null"); v = Value(); break;
        case 't': ok = literal("true"); v = Value(true); break;
        case 'f': ok = literal("false"); v = Value(false); break;
        case '"': { std::string s; ok = string(s); v = Value(std::move(s)); break; }
        case '[': {
            p++;
            Array a;
            ws();
            if (p < end && *p == ']') { p++; v = Value(std::move(a)); break; }
            while (ok) {
                Value item;
                if (!(ok = value(item))) break;
                a.push_back(std::move(item));
                ws();
                if (p < end && *p == ',') { p++; continue; }
                if (p < end && *p == ']') { p++; break; }
                ok = fail("expected , or ]");
            }
            v = Value(std::move(a));
            break;
        }
        case '{': {
            p++;
            Object o;
            ws();
            if (p < end && *p == '}') { p++; v = Value(std::move(o)); break; }
            while (ok) {
                ws();
                if (p >= end || *p != '"') { ok = fail("expected a key"); break; }
                std::string k;
                if (!(ok = string(k))) break;
                ws();
                if (p >= end || *p != ':') { ok = fail("expected :"); break; }
                p++;
                Value item;
                if (!(ok = value(item))) break;
                o[k] = std::move(item);  // the last duplicate wins, as in serde_json
                ws();
                if (p < end && *p == ',') { p++; continue; }
                if (p < end && *p == '}') { p++; break; }
                ok = fail("expected , or }");
            }
            v = Value(std::move(o));
            break;
        }
        default:
            if (*p == '-' || (*p >= '0' && *p <= '9')) ok = number(v);
            else ok = fail("expected value");
        }
        depth--;
        return ok;
    }
};

} // namespace

std::optional<Value> Value::parse(const std::string &text, std::string *error) {
    Parser ps{text.data(), text.data() + text.size(), {}};
    Value v;
    if (!ps.value(v)) {
        if (error) *error = ps.err;
        return std::nullopt;
    }
    ps.ws();
    if (ps.p != ps.end) {
        if (error) *error = "trailing characters";
        return std::nullopt;
    }
    return v;
}

} // namespace mg
