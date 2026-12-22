#include "ecu_json.hpp"

#include <cassert>
#include <iostream>

int main() {
    auto v = ecu::json::parse(R"({"a":1,"b":-2.5,"c":true,"d":null,"e":"hi\n\"中文\"\u0041","f":[1,2,3]})");
    assert(v.has_value() && v->is_object());
    assert(v->get("a")->as_int() == 1);
    assert(v->get("b")->as_double() == -2.5);
    assert(v->get("c")->as_bool() == true);
    assert(v->get("d")->is_null());
    assert(v->get("e")->as_string() == "hi\n\"中文\"A");
    assert(v->get("f")->as_array().size() == 3);

    const std::string dumped = ecu::json::dump(*v);
    auto v2 = ecu::json::parse(dumped);
    assert(v2.has_value() && *v == *v2);

    // Surrogate pair decoding (U+1F600 grinning face)
    auto emoji = ecu::json::parse(R"("\uD83D\uDE00")");
    assert(emoji.has_value() && emoji->as_string() == "\xF0\x9F\x98\x80");

    // Exercise every lane in the bulk scanner, with and without a full
    // final word. Check escaping independently of the round trip.
    for (size_t prefix = 0; prefix < 24; ++prefix) {
        const std::string left(prefix, 'A');
        for (int i = 0; i < 128; ++i) {
            const std::string raw = left + static_cast<char>(i) + "中文/+Q=";
            const std::string wrapped = "\"" + raw + "\"";
            const auto encoded = ecu::json::dump(raw);
            const auto decoded = ecu::json::parse(encoded);
            assert(decoded && decoded->as_string() == raw);
            if (i < 32 || i == '"' || i == '\\') {
                assert(encoded != wrapped);
                assert(!ecu::json::parse(wrapped));
            } else {
                assert(encoded == wrapped);
            }
        }
        const std::string escaped = "\"" + left + R"(\u0041\\\"\n\t\b\f\r\/\uD83D\uDE00")";
        auto parsed = ecu::json::parse(escaped);
        assert(parsed && parsed->as_string() == left + "A\\\"\n\t\b\f\r/😀");
        assert(!ecu::json::parse("\"" + left + "\\"));
        assert(!ecu::json::parse("\"" + left + "\\uDD"));
    }
    const std::string large = std::string(4 * 1024 * 1024 + 7, 'B') + "/+==";
    const auto wire = "{\"jpeg\":\"" + large + "\",\"seq\":12}";
    ecu::json::MemberSpans offsets;
    const auto full = ecu::json::parse_settings(wire, offsets);
    assert(full && full->get("jpeg")->as_string() == large);
    assert(ecu::json::dump(*full) == wire);
    assert(offsets.at("jpeg").end - offsets.at("jpeg").value_start == large.size() + 2);
    assert(!ecu::json::parse("\"" + large));
    assert(!ecu::json::parse("\"" + large + "\x01\""));
    assert(!ecu::json::parse_settings("{\"a\":1,\"\\u0061\":2}", offsets));

    // Reject malformed inputs
    assert(!ecu::json::parse("{bad}").has_value());
    assert(!ecu::json::parse("[1,2,]").has_value());
    assert(!ecu::json::parse("123 trailing").has_value());
    assert(!ecu::json::parse(std::string(80, '[') + std::string(80, ']')).has_value());

    std::cout << "PASS test_ecu_json\n";
    return 0;
}
