#include "ecu_commands.hpp"

#include <cassert>
#include <iostream>

int main() {
    auto p1 = ecu::commands::parse_line("click 340, 220 right x2");
    assert(p1 && std::holds_alternative<ecu::commands::ParsedCommand>(*p1));
    auto c1 = std::get<ecu::commands::ParsedCommand>(*p1);
    assert(c1.verb == "click" && c1.is_mutating() && !c1.is_guide_safe());
    assert(c1.args["x"].as_int() == 340 && c1.args["y"].as_int() == 220);
    assert(c1.args["button"].as_string() == "right" && c1.args["count"].as_int() == 2);

    auto p2 = ecu::commands::parse_line("1. `press ctrl+alt+del`");
    assert(p2 && std::holds_alternative<ecu::commands::ParsedCommand>(*p2));
    auto c2 = std::get<ecu::commands::ParsedCommand>(*p2);
    assert(c2.verb == "press");
    assert(c2.args["keys"].as_array()[0].as_string() == "control");
    assert(c2.args["keys"].as_array()[1].as_string() == "option");
    assert(c2.args["keys"].as_array()[2].as_string() == "delete");

    auto p3 = ecu::commands::parse_line("type #12 \"hello\\nworld\"");
    assert(p3 && std::holds_alternative<ecu::commands::ParsedCommand>(*p3));
    auto c3 = std::get<ecu::commands::ParsedCommand>(*p3);
    assert(c3.verb == "el_type" && c3.is_element_ref());
    assert(c3.args["n"].as_int() == 12 && c3.args["text"].as_string() == "hello\nworld");

    auto p4 = ecu::commands::parse_line("right_click(100, 200)");
    assert(p4 && std::holds_alternative<ecu::commands::ParsedCommand>(*p4));
    auto c4 = std::get<ecu::commands::ParsedCommand>(*p4);
    assert(c4.verb == "click" && c4.args["button"].as_string() == "right");

    // Prose / empty / comments return nullopt
    assert(!ecu::commands::parse_line("").has_value());
    assert(!ecu::commands::parse_line("```").has_value());
    assert(!ecu::commands::parse_line("I will click the button now.").has_value());

    // Invalid args return ParseError
    auto e1 = ecu::commands::parse_line("wait 99999");
    assert(e1 && std::holds_alternative<ecu::commands::ParseError>(*e1));
    auto e2 = ecu::commands::parse_line("copy 1 2 3 4");
    assert(e2 && std::holds_alternative<ecu::commands::ParseError>(*e2));

    auto p5 = ecu::commands::parse_line("hold mouse right");
    assert(p5 && std::get<ecu::commands::ParsedCommand>(*p5).verb == "hold_mouse");

    std::cout << "PASS test_ecu_commands\n";
    return 0;
}
