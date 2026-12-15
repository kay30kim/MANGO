// A small JSON value with serde_json's semantics, so that what the studio records, serves and prints
// is the same data, byte for byte, as before:
//   - objects keep their keys sorted (std::map), like serde_json without preserve_order
//   - integers stay integers: non-negative ones are unsigned, negative ones signed, others float
//   - reading a missing key or index gives null (never throws)
//   - as_u64/as_i64/as_f64/as_str/as_bool return nothing when the type does not match
//   - floats print in ryu's shortest form ("1.0", "0.25", "1e21"); NaN and infinities print as null
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mg {

class Value;
using Array = std::vector<Value>;
using Object = std::map<std::string, Value>;

class Value {
public:
    enum class Type { Null, Bool, UInt, Int, Float, String, Array, Object };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : t_(Type::Bool), b_(b) {}
    Value(int v) { set_signed(v); }
    Value(long v) { set_signed(v); }
    Value(long long v) { set_signed(v); }
    Value(unsigned v) : t_(Type::UInt), u_(v) {}
    Value(unsigned long v) : t_(Type::UInt), u_(v) {}
    Value(unsigned long long v) : t_(Type::UInt), u_(v) {}
    Value(double v) : t_(Type::Float), f_(v) {}
    Value(const char *s) : t_(Type::String), s_(s) {}
    Value(std::string s) : t_(Type::String), s_(std::move(s)) {}
    Value(Array a) : t_(Type::Array), a_(std::move(a)) {}
    Value(Object o) : t_(Type::Object), o_(std::move(o)) {}
    template <class T> Value(const std::optional<T> &o) { if (o) *this = Value(*o); }

    static Value object() { return Value(Object{}); }
    static Value array() { return Value(Array{}); }

    Type type() const { return t_; }
    bool is_null() const { return t_ == Type::Null; }
    bool is_bool() const { return t_ == Type::Bool; }
    bool is_number() const { return t_ == Type::UInt || t_ == Type::Int || t_ == Type::Float; }
    bool is_u64() const { return t_ == Type::UInt; }
    bool is_i64() const { return t_ == Type::Int || (t_ == Type::UInt && u_ <= (uint64_t)INT64_MAX); }
    bool is_f64() const { return t_ == Type::Float; }
    bool is_string() const { return t_ == Type::String; }
    bool is_array() const { return t_ == Type::Array; }
    bool is_object() const { return t_ == Type::Object; }

    std::optional<uint64_t> as_u64() const;
    std::optional<int64_t> as_i64() const;
    std::optional<double> as_f64() const;
    std::optional<bool> as_bool() const;
    const std::string *as_str() const { return t_ == Type::String ? &s_ : nullptr; }
    std::string str_or(const std::string &d) const { return t_ == Type::String ? s_ : d; }
    uint64_t u64_or(uint64_t d) const { auto v = as_u64(); return v ? *v : d; }
    int64_t i64_or(int64_t d) const { auto v = as_i64(); return v ? *v : d; }
    double f64_or(double d) const { auto v = as_f64(); return v ? *v : d; }
    const Array *as_array() const { return t_ == Type::Array ? &a_ : nullptr; }
    Array *as_array_mut() { return t_ == Type::Array ? &a_ : nullptr; }
    const Object *as_object() const { return t_ == Type::Object ? &o_ : nullptr; }
    Object *as_object_mut() { return t_ == Type::Object ? &o_ : nullptr; }
    // Elements of an array, or none (iterate without checking the type).
    const Array &items() const;

    // serde's Index: null for a missing key, a non-object or an index out of range.
    const Value &operator[](const std::string &k) const;
    const Value &operator[](const char *k) const { return (*this)[std::string(k)]; }
    const Value &operator[](size_t i) const;
    const Value &operator[](int i) const { return (*this)[(size_t)i]; }
    // on a mutable Value too, so that v[0] never converts 0 to a null key pointer
    const Value &operator[](size_t i) { return static_cast<const Value &>(*this)[i]; }
    const Value &operator[](int i) { return static_cast<const Value &>(*this)[(size_t)i]; }
    // serde's IndexMut: null becomes an object; inserts missing keys.
    Value &operator[](const std::string &k);
    Value &operator[](const char *k) { return (*this)[std::string(k)]; }
    Value &at(size_t i) { return a_.at(i); }
    // serde's get: nullptr when missing.
    const Value *get(const std::string &k) const;
    // RFC 6901 pointer, as serde's Value::pointer.
    const Value *pointer(const std::string &ptr) const;

    size_t size() const { return t_ == Type::Array ? a_.size() : t_ == Type::Object ? o_.size() : 0; }
    void push(Value v);
    bool erase(const std::string &k) { return t_ == Type::Object && o_.erase(k) > 0; }

    bool operator==(const Value &o) const;
    bool operator!=(const Value &o) const { return !(*this == o); }

    std::string dump() const;    // compact, as serde_json::to_string
    std::string pretty() const;  // two-space indentation, as serde_json::to_string_pretty
    static std::optional<Value> parse(const std::string &text, std::string *error = nullptr);

private:
    template <class S> void set_signed(S v) {
        if (v >= 0) { t_ = Type::UInt; u_ = (uint64_t)v; } else { t_ = Type::Int; i_ = (int64_t)v; }
    }
    void write(std::string &out, int indent, int depth) const;

    Type t_ = Type::Null;
    bool b_ = false;
    uint64_t u_ = 0;
    int64_t i_ = 0;
    double f_ = 0.0;
    std::string s_;
    Array a_;
    Object o_;
};

// serde's comparisons between a Value and a primitive.
inline bool operator==(const Value &v, const char *s) { auto p = v.as_str(); return p && *p == s; }
inline bool operator==(const Value &v, const std::string &s) { auto p = v.as_str(); return p && *p == s; }
inline bool operator==(const Value &v, bool b) { auto x = v.as_bool(); return x && *x == b; }
inline bool operator==(const Value &v, int n) { auto x = v.as_i64(); return x && *x == n; }
inline bool operator==(const Value &v, int64_t n) { auto x = v.as_i64(); return x && *x == n; }
inline bool operator==(const Value &v, uint64_t n) { auto x = v.as_u64(); return x && *x == n; }
inline bool operator==(const Value &v, double n) { auto x = v.as_f64(); return x && *x == n; }
inline bool operator!=(const Value &v, const char *x) { return !(v == x); }
inline bool operator!=(const Value &v, const std::string &x) { return !(v == x); }
inline bool operator!=(const Value &v, bool x) { return !(v == x); }
inline bool operator!=(const Value &v, int x) { return !(v == x); }
inline bool operator!=(const Value &v, int64_t x) { return !(v == x); }
inline bool operator!=(const Value &v, uint64_t x) { return !(v == x); }
inline bool operator!=(const Value &v, double x) { return !(v == x); }

// Builds an object from key/value pairs: obj({{"a", 1}, {"b", "x"}}).
inline Value obj(std::initializer_list<std::pair<const std::string, Value>> kv) { return Value(Object(kv)); }
inline Value arr(std::initializer_list<Value> items) { return Value(Array(items)); }

// Shortest round-trip text of a finite double, in ryu's layout (serde_json's float output).
std::string fmt_f64(double v);
// serde_json's string escaping, with the quotes.
std::string quote(const std::string &s);

} // namespace mg
