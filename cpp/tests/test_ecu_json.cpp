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

    // Reject malformed inputs
    assert(!ecu::json::parse("{bad}").has_value());
    assert(!ecu::json::parse("[1,2,]").has_value());
    assert(!ecu::json::parse("123 trailing").has_value());
    assert(!ecu::json::parse(std::string(80, '[') + std::string(80, ']')).has_value());

    std::cout << "PASS test_ecu_json\n";
    return 0;
}
