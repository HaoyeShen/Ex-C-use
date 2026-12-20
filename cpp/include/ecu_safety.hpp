#pragma once

#include "ecu_commands.hpp"
#include "ecu_json.hpp"

#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace ecu::safety {

struct Verdict {
    std::string action;   // "allow" | "confirm" | "deny"
    std::string reason;
    double risk = 0.0;
    std::string backend = "cpp_gate";
};

/// Normalizes a client-reported held key name (e.g. "mouse_left" -> "mouse",
/// "ctrl" -> "control", "alt" -> "option", "win" -> "cmd", "rightctrl" -> "control").
std::string normalize_reported_key(std::string_view name);

/// Returns true if the text contains high-risk irreversible action keywords (EN/ZH).
bool is_risky_text(std::string_view text);

/// Returns true if the button/control label clearly backs out of a risky dialog.
bool is_back_out_label(std::string_view label);

/// C++20 rule-based SafetyGate matching the core Python SafetyGate contract:
/// 1. Hard deny rules (dangerous shell text, curl|sh, rm -rf /, etc.)
/// 2. Always-confirm close/quit shortcuts (cmd+q, cmd+w) even with confirmations=false
/// 3. High-risk shortcuts & risky typed newlines / risky focused controls
/// 4. Held-modifier merging against client.state.held
/// 5. Consecutive typed_line accumulation checked on Return/Enter
class SafetyGate {
public:
    SafetyGate() = default;

    /// Evaluates one parsed command against rules, held modifiers, and focus.
    /// Does not mutate typed_line or held; call record_executed() after ok.
    Verdict evaluate(const ecu::commands::ParsedCommand& cmd,
                     bool confirmations,
                     const std::set<std::string>& reported_held,
                     std::string_view ax_focus_title,
                     std::string_view platform = "macos") const;

    /// Updates tracked held keys and typed_line accumulator after a command runs.
    void record_executed(const ecu::commands::ParsedCommand& cmd,
                         const std::set<std::string>& reported_held);

    /// Resets transient input state (e.g., on stop or disconnect).
    void reset();

    /// Exposes quit/close check directly (used even when confirmations=false).
    static std::string check_close_combo(const std::set<std::string>& active_keys,
                                         std::string_view platform = "macos");

private:
    std::set<std::string> held_;
    std::string typed_line_;
    bool typed_overflow_ = false;

    static constexpr size_t kTypedLineCap = 4096;
};

/// Offline rule-based decider matching `decide/local.py` for predicate / choice / score questions.
ecu::json::Value decide_local(const ecu::json::Value& questions);

}  // namespace ecu::safety
