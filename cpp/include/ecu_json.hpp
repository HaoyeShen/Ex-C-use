#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ecu::json {

class Value {
public:
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value, std::less<>>;
    using Storage = std::variant<std::nullptr_t, bool, int64_t, double, std::string, Array, Object>;

    Value() : data_(nullptr) {}
    Value(std::nullptr_t) : data_(nullptr) {}
    Value(bool b) : data_(b) {}
    Value(int i) : data_(static_cast<int64_t>(i)) {}
    Value(int64_t i) : data_(i) {}
    Value(double d) : data_(d) {}
    Value(std::string s) : data_(std::move(s)) {}
    Value(const char* s) : data_(std::string(s ? s : "")) {}
    Value(std::string_view s) : data_(std::string(s)) {}
    Value(Array a) : data_(std::move(a)) {}
    Value(Object o) : data_(std::move(o)) {}

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(data_); }
    bool is_bool() const { return std::holds_alternative<bool>(data_); }
    bool is_int() const { return std::holds_alternative<int64_t>(data_); }
    bool is_double() const { return std::holds_alternative<double>(data_); }
    bool is_number() const { return is_int() || is_double(); }
    bool is_string() const { return std::holds_alternative<std::string>(data_); }
    bool is_array() const { return std::holds_alternative<Array>(data_); }
    bool is_object() const { return std::holds_alternative<Object>(data_); }

    bool as_bool(bool def = false) const { return is_bool() ? std::get<bool>(data_) : def; }
    int64_t as_int(int64_t def = 0) const {
        if (is_int()) return std::get<int64_t>(data_);
        if (is_double()) return static_cast<int64_t>(std::get<double>(data_));
        return def;
    }
    double as_double(double def = 0.0) const {
        if (is_double()) return std::get<double>(data_);
        if (is_int()) return static_cast<double>(std::get<int64_t>(data_));
        return def;
    }
    const std::string& as_string() const { return std::get<std::string>(data_); }
    std::string as_string_or(std::string_view def) const {
        return is_string() ? std::get<std::string>(data_) : std::string(def);
    }
    const Array& as_array() const { return std::get<Array>(data_); }
    Array& as_array() { return std::get<Array>(data_); }
    const Object& as_object() const { return std::get<Object>(data_); }
    Object& as_object() { return std::get<Object>(data_); }

    const Value* get(std::string_view key) const {
        if (!is_object()) return nullptr;
        const auto& obj = std::get<Object>(data_);
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
    Value* get_mut(std::string_view key) {
        if (!is_object()) return nullptr;
        auto& obj = std::get<Object>(data_);
        auto it = obj.find(std::string(key));
        return it == obj.end() ? nullptr : &it->second;
    }
    bool contains(std::string_view key) const { return get(key) != nullptr; }

    Value& operator[](const std::string& key) {
        if (!is_object()) data_ = Object{};
        return std::get<Object>(data_)[key];
    }

    static Value object() { return Value(Object{}); }
    static Value array() { return Value(Array{}); }

    bool operator==(const Value& other) const { return data_ == other.data_; }

private:
    Storage data_;
};

/// Parses a UTF-8 JSON string (RFC 8259). Returns std::nullopt on syntax error or excessive nesting.
std::optional<Value> parse(std::string_view input, std::string* error_out = nullptr);

// Byte offsets for editing one member without reformatting unrelated settings.
struct MemberSpan {
    size_t key_start;
    size_t value_start;
    size_t end;
};
using MemberSpans = std::map<std::string, MemberSpan, std::less<>>;
std::optional<Value> parse_settings(std::string_view input, MemberSpans& members);

/// Serializes a Value to compact JSON without unnecessary whitespace.
std::string dump(const Value& value);

/// Escapes a raw string as a JSON string literal content (without surrounding quotes).
void append_escaped_string(std::string& out, std::string_view s);

}  // namespace ecu::json
