#pragma once

#include "ecu_json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ecu::commands {

struct ParsedCommand {
    std::string verb;
    ecu::json::Value args = ecu::json::Value::object();
    std::string raw;

    bool is_mutating() const;
    bool is_guide_safe() const;
    bool is_coord_verb() const;
    bool is_element_ref() const;
};

struct ParseError {
    std::string message;
    std::string raw;
};

using ParseResult = std::variant<ParsedCommand, ParseError>;

/// Parses a single command line following `commands.py` grammar (lenient bullets,
/// backticks, commas, parentheses, smart quotes, aliases, `#N` element refs).
/// Returns std::nullopt if the line is empty, comment/fence, or non-command prose.
std::optional<ParseResult> parse_line(std::string_view line);

/// Normalizes a key name (e.g., "ctrl" -> "control", "alt" -> "option", "win" -> "cmd", "esc" -> "escape").
std::string normalize_key(std::string_view raw);

/// Validates a keyboard shortcut combo like "cmd+shift+s" and returns normalized parts.
std::optional<std::vector<std::string>> parse_combo(std::string_view combo);

/// Double-quotes a string matching `commands.py:quote`.
std::string quote_string(std::string_view text);

}  // namespace ecu::commands
