#pragma once

#include "ecu_json.hpp"
#include "ecu_planner.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

namespace ecu::point {

struct PointRequest {
    std::string instruction;
    std::string mode = "background";
    std::string provider_spec;
    std::string dexter_url;  // optional ws://.../ws or empty for model grounding
};

struct PointResult {
    std::string status;  // "done" | "error" | "stopped"
    std::string detail;
    std::vector<std::string> lines;
    double elapsed_ms = 0.0;
};

/// Validates an external dexter-server WebSocket URL without ever leaking userinfo/secrets.
bool validate_dexter_url(const std::string& url, std::string& error_out);

/// Resolves a single short pointer instruction into concrete Ex C-use lines (`click x y`, etc.)
/// using the current frame snapshot and executes them through `execute_line`.
PointResult execute_point(const PointRequest& req,
                          const ecu::planner::FrameSnapshot& frame,
                          const std::function<bool(const std::string& line, std::string& reply_out)>& execute_line,
                          const std::atomic<bool>& cancelled);

}  // namespace ecu::point
