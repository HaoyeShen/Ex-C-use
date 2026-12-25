#pragma once

#include "ecu_json.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ecu::planner {

struct ProviderSpec {
    std::string vendor;
    std::string model;
    std::string base_url;
    std::string api_key;

    bool is_external() const { return vendor == "archive-external"; }
    bool is_cli_harness() const {
        return vendor == "codex" || vendor == "codex-key" || vendor == "chatgpt" ||
               vendor == "claude-code" || vendor == "dsh" || vendor == "gemini-cli";
    }
};

struct FrameSnapshot {
    uint64_t seq = 0;
    int width = 0;
    int height = 0;
    std::string jpeg_b64;
    std::string target_app;
    bool changed = true;
    int64_t hold_generation = 0;
    std::string last_input;
    bool app_only = false;
    std::string native_table_id;
    std::string native_window_label;
    std::string native_controls_text;
    bool browser_address_guard = false;
};

// Internal-only preconditions, never accepted from MCP or inferred as new input.
struct BrowserGuard {
    enum class Kind { fill, submit };
    Kind kind;
    std::string url;
    // The exact previous action's frame. A later model turn may already
    // have observed the post-action frame, so comparing to its new plan
    // would incorrectly require yet another refresh.
    uint64_t after_seq = 0;
    double captured_after = -1;
};

inline constexpr int kMinConsecutiveRefusals = 1;
inline constexpr int kMaxConsecutiveRefusals = 8;
inline constexpr int kMaxAllowedConsecutiveRefusals = 30;

inline int clamp_max_consecutive_refusals(int64_t value) {
    if (value <= 0) return kMaxConsecutiveRefusals;
    return static_cast<int>(std::clamp<int64_t>(value, kMinConsecutiveRefusals, kMaxAllowedConsecutiveRefusals));
}

struct TaskRequest {
    int64_t task_id = 0;
    std::string text;
    std::string provider_spec;
    std::string mode = "background";
    int max_turns = 0;     // 0 = unlimited until done/blocked/stopped
    int max_seconds = 0;   // 0 = unlimited
    int max_consecutive_refusals = kMaxConsecutiveRefusals;
    // Text-only turns from the same owner. Never reuse a frame, table or approval.
    std::vector<std::pair<std::string, std::string>> dialogue;
    bool inherited_form_only = false;
};

struct TaskResult {
    std::string status;   // "done" | "stopped" | "error" | "max_turns" | "timeout"
    std::string summary;
    std::string error;
    int turns = 0;
    std::string reply_kind; // Only explicit model note / done, never a safety stop.
    bool form_only = false;
};

/// Parses `<vendor>:<model>` and resolves default URL + env API key cleanly.
ProviderSpec resolve_provider(const std::string& spec);

/// Builds the system prompt for Wingpin's streaming line-by-line action grammar.
std::string build_system_prompt(int width, int height, const std::string& mode,
                                const std::vector<std::string>& app_notes,
                                const FrameSnapshot* frame = nullptr, bool fill_only = false);

/// Streams one model turn into `on_line` callback for each complete non-empty line.
/// Returns empty string on success, or an error message on failure.
std::string stream_model_turn(const ProviderSpec& provider,
                              const std::string& system_prompt,
                              const ecu::json::Value& messages,
                              const FrameSnapshot& frame,
                              const std::function<bool(const std::string& line)>& on_line,
                              const std::atomic<bool>& cancelled,
                              std::string* full_text_out = nullptr);

// Only a definite pre-dispatch refusal allows the planner to reconsider
// the route. A lost acknowledgement must never trigger an implicit replay.
struct ActionReply {
    enum class State { executed, refused, interrupted };
    State state;
    std::string feedback;
    std::optional<bool> changed = std::nullopt;
};

/// Host callbacks connecting the C++20 planner to a live Hub::Session.
struct PlannerHost {
    std::function<std::optional<FrameSnapshot>(std::string& err_out)> observe;
    std::function<ActionReply(const std::string& line,
                              const std::string& mode,
                              const std::string& expected_table,
                              const BrowserGuard* guard)> execute_line;
    std::function<void(const std::string& status, const std::string& summary, int turns)> on_progress;
    std::function<void(const std::string& text)> on_say;
    bool owner_conversation = false;
    // Optional native actions enrich an already-safe snapshot. The guarded
    // omnibox route has its own stricter checks and cannot use this table.
    std::function<void(FrameSnapshot&)> attach_controls;
    // False if a privacy boundary invalidated the frame during inference.
    std::function<bool()> frame_current;
    // A provider retry needs new evidence, never the frame of the failed turn.
    std::function<void(uint64_t seq)> require_new_frame;
    // Read at the refusal boundary so owner changes apply even during a turn.
    std::function<int()> refusal_limit;
};

/// Runs a complete multi-turn task loop in C++20 until done, stopped, or limit reached.
TaskResult run_task_loop(const TaskRequest& req,
                         const PlannerHost& host,
                         const std::atomic<bool>& cancelled);

}  // namespace ecu::planner
