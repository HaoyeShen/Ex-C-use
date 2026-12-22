#include "ecu_json.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace ecu::json {
namespace {

constexpr int kMaxDepth = 64;

// Find the first byte requiring JSON string handling. The same scan is used
// for decoding and encoding, including control bytes in untrusted input.
size_t literal_end(std::string_view input, size_t pos) {
    constexpr uint64_t ones = 0x0101010101010101ULL;
    constexpr uint64_t high = ones * 0x80;
    const auto has_zero = [](uint64_t v) { return (v - ones) & ~v & high; };
    while (input.size() - pos >= sizeof(uint64_t)) {
        uint64_t word;
        // Unaligned and endian-independent, with no read past the input.
        std::memcpy(&word, input.data() + pos, sizeof(word));
        const auto controls = (word - ones * 0x20) & ~word & high;
        if (controls | has_zero(word ^ (ones * '"')) | has_zero(word ^ (ones * '\\'))) break;
        pos += sizeof(word);
    }
    while (pos < input.size()) {
        auto byte = static_cast<unsigned char>(input[pos]);
        if (byte == '"' || byte == '\\' || byte < 0x20) break;
        ++pos;
    }
    return pos;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

class Parser {
public:
    explicit Parser(std::string_view input, MemberSpans* members = nullptr) : s_(input), members_(members) {}

    std::optional<Value> run(std::string* err) {
        skip_ws();
        auto val = parse_value(0);
        if (!val) {
            if (err) *err = err_;
            return std::nullopt;
        }
        skip_ws();
        if (pos_ != s_.size()) {
            if (err) *err = "trailing characters after JSON value";
            return std::nullopt;
        }
        return val;
    }

private:
    std::string_view s_;
    MemberSpans* members_;
    size_t pos_ = 0;
    std::string err_;

    bool fail(const char* msg) {
        if (err_.empty()) err_ = msg;
        return false;
    }

    void skip_ws() {
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    bool consume(char ch) {
        if (pos_ < s_.size() && s_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool match_literal(std::string_view lit) {
        if (s_.substr(pos_, lit.size()) == lit) {
            pos_ += lit.size();
            return true;
        }
        return false;
    }

    std::optional<uint32_t> parse_hex4() {
        if (pos_ + 4 > s_.size()) {
            fail("truncated unicode escape");
            return std::nullopt;
        }
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            val <<= 4;
            if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(10 + c - 'A');
            else {
                fail("invalid hex digit in unicode escape");
                return std::nullopt;
            }
        }
        return val;
    }

    std::optional<std::string> parse_string() {
        if (!consume('"')) {
            fail("expected '\"'");
            return std::nullopt;
        }
        std::string out;
        while (pos_ < s_.size()) {
            const size_t start = pos_;
            pos_ = literal_end(s_, start);
            if (pos_ == s_.size()) break;
            if (pos_ != start) out.append(s_.data() + start, pos_ - start);
            const unsigned char ch = static_cast<unsigned char>(s_[pos_++]);
            if (ch == '"') return out;
            if (ch < 0x20) {
                fail("unescaped control character in string");
                return std::nullopt;
            }
            if (pos_ >= s_.size()) {
                fail("unterminated escape sequence");
                return std::nullopt;
            }
            const char esc = s_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    auto hi = parse_hex4();
                    if (!hi) return std::nullopt;
                    uint32_t cp = *hi;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (!match_literal("\\u")) {
                            fail("missing low surrogate");
                            return std::nullopt;
                        }
                        auto lo = parse_hex4();
                        if (!lo || *lo < 0xDC00 || *lo > 0xDFFF) {
                            fail("invalid low surrogate");
                            return std::nullopt;
                        }
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (*lo - 0xDC00));
                    }
                    append_utf8(out, cp);
                    break;
                }
                default:
                    fail("invalid escape character");
                    return std::nullopt;
            }
        }
        fail("unterminated string");
        return std::nullopt;
    }

    std::optional<Value> parse_number() {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size()) {
            fail("invalid number");
            return std::nullopt;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else if (s_[pos_] >= '1' && s_[pos_] <= '9') {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        } else {
            fail("invalid number");
            return std::nullopt;
        }
        bool is_float = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                fail("invalid fractional number");
                return std::nullopt;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                fail("invalid exponent");
                return std::nullopt;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        const std::string_view token = s_.substr(start, pos_ - start);
        if (!is_float) {
            int64_t v = 0;
            auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), v);
            if (ec == std::errc() && ptr == token.data() + token.size()) return Value(v);
        }
        std::string tmp(token);
        char* end = nullptr;
        const double d = std::strtod(tmp.c_str(), &end);
        if (!end || end != tmp.c_str() + tmp.size() || !std::isfinite(d)) {
            fail("number out of range");
            return std::nullopt;
        }
        return Value(d);
    }

    std::optional<Value> parse_array(int depth) {
        if (depth >= kMaxDepth) {
            fail("maximum nesting depth exceeded");
            return std::nullopt;
        }
        ++pos_;  // '['
        skip_ws();
        Value::Array arr;
        if (consume(']')) return Value(std::move(arr));
        while (true) {
            auto item = parse_value(depth + 1);
            if (!item) return std::nullopt;
            arr.push_back(std::move(*item));
            skip_ws();
            if (consume(']')) return Value(std::move(arr));
            if (!consume(',')) {
                fail("expected ',' or ']' in array");
                return std::nullopt;
            }
            skip_ws();
        }
    }

    std::optional<Value> parse_object(int depth) {
        if (depth >= kMaxDepth) {
            fail("maximum nesting depth exceeded");
            return std::nullopt;
        }
        ++pos_;  // '{'
        skip_ws();
        Value::Object obj;
        if (consume('}')) return Value(std::move(obj));
        while (true) {
            const size_t key_start = pos_;
            auto key = parse_string();
            if (!key) return std::nullopt;
            if (members_ && obj.contains(*key)) {
                fail("duplicate key in settings");
                return std::nullopt;
            }
            skip_ws();
            if (!consume(':')) {
                fail("expected ':' after object key");
                return std::nullopt;
            }
            skip_ws();
            const size_t value_start = pos_;
            auto val = parse_value(depth + 1);
            if (!val) return std::nullopt;
            if (members_ && depth == 0) {
                members_->emplace(*key, MemberSpan{key_start, value_start, pos_});
            }
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skip_ws();
            if (consume('}')) return Value(std::move(obj));
            if (!consume(',')) {
                fail("expected ',' or '}' in object");
                return std::nullopt;
            }
            skip_ws();
        }
    }

    std::optional<Value> parse_value(int depth) {
        skip_ws();
        if (pos_ >= s_.size()) {
            fail("unexpected end of JSON input");
            return std::nullopt;
        }
        const char c = s_[pos_];
        if (c == '{') return parse_object(depth);
        if (c == '[') return parse_array(depth);
        if (c == '"') {
            auto str = parse_string();
            return str ? std::optional<Value>(std::move(*str)) : std::nullopt;
        }
        if (c == 't') {
            if (match_literal("true")) return Value(true);
            fail("invalid literal");
            return std::nullopt;
        }
        if (c == 'f') {
            if (match_literal("false")) return Value(false);
            fail("invalid literal");
            return std::nullopt;
        }
        if (c == 'n') {
            if (match_literal("null")) return Value(nullptr);
            fail("invalid literal");
            return std::nullopt;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        fail("unexpected character in JSON");
        return std::nullopt;
    }
};

void dump_value(std::string& out, const Value& v) {
    if (v.is_null()) {
        out.append("null");
    } else if (v.is_bool()) {
        out.append(v.as_bool() ? "true" : "false");
    } else if (v.is_int()) {
        char buf[32];
        auto [ptr, ec] = std::to_chars(buf, buf + sizeof(buf), v.as_int());
        out.append(buf, static_cast<size_t>(ptr - buf));
    } else if (v.is_double()) {
        const double d = v.as_double();
        if (!std::isfinite(d)) {
            out.append("null");
        } else {
            char buf[64];
            const int n = std::snprintf(buf, sizeof(buf), "%.17g", d);
            out.append(buf, static_cast<size_t>(std::max(0, n)));
        }
    } else if (v.is_string()) {
        out.push_back('"');
        append_escaped_string(out, v.as_string());
        out.push_back('"');
    } else if (v.is_array()) {
        out.push_back('[');
        const auto& arr = v.as_array();
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) out.push_back(',');
            dump_value(out, arr[i]);
        }
        out.push_back(']');
    } else if (v.is_object()) {
        out.push_back('{');
        bool first = true;
        for (const auto& [k, val] : v.as_object()) {
            if (!first) out.push_back(',');
            first = false;
            out.push_back('"');
            append_escaped_string(out, k);
            out.append("\":");
            dump_value(out, val);
        }
        out.push_back('}');
    }
}

}  // namespace

void append_escaped_string(std::string& out, std::string_view s) {
    // Leave room for the JSON envelope after a large, usually Base64, payload.
    if (s.size() >= 4096 && s.size() > out.capacity() - out.size())
        out.reserve(out.size() + s.size() + 256);
    size_t pos = 0;
    while (pos < s.size()) {
        const size_t end = literal_end(s, pos);
        if (end != pos) out.append(s.data() + pos, end - pos);
        if (end == s.size()) break;
        const auto ch = static_cast<unsigned char>(s[end]);
        pos = end + 1;
        switch (ch) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (ch < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
}

std::optional<Value> parse(std::string_view input, std::string* error_out) {
    Parser p(input);
    return p.run(error_out);
}

std::optional<Value> parse_settings(std::string_view input, MemberSpans& members) {
    members.clear();
    auto value = Parser(input, &members).run(nullptr);
    if (!value || !value->is_object()) return std::nullopt;
    return value;
}

std::string dump(const Value& value) {
    std::string out;
    out.reserve(64);
    dump_value(out, value);
    return out;
}

}  // namespace ecu::json
