#pragma once

#include "ecu_transport.hpp"

#include "ecu_json.hpp"

#include <istream>
#include <mutex>
#include <ostream>
#include <string>

namespace ecu::mcp {

/// Reuses a single Unix Domain Socket connection for continuous control
/// (`act`/`step`/`finish_control`); `stop` and read ops always use fresh sockets.
class ControlBridge {
public:
    ControlBridge() = default;
    ~ControlBridge();

    ControlBridge(const ControlBridge&) = delete;
    ControlBridge& operator=(const ControlBridge&) = delete;

    /// Resolves the active Unix Domain Socket path respecting EX_C_USE_PORT
    /// and ~/.ex-c-use/app-endpoint validation.
    static std::string resolve_socket_path();

    /// Sends one control request and returns response `value` or error string.
    bool call(const std::string& op,
              const ecu::json::Value& args,
              bool continuous,
              ecu::json::Value& out_value,
              std::string& out_error);

    void close_stream();

private:
    std::mutex stream_mu_;
    Control stream_fd_ = -1;
    std::string stream_path_;
    std::string carry_;
    bool sending_ = false;
    std::mutex read_mu_;
    Control read_fd_ = -1;
    std::string read_path_;
    std::string read_carry_;
};

/// Pure C++20 MCP stdio server implementing JSON-RPC 2.0 and all 14 ex_c_use_* tools.
class StdioServer {
public:
    explicit StdioServer(std::string client_name = "");

    /// Processes a single JSON-RPC request and returns optional response JSON (nullopt for notifications).
    std::optional<ecu::json::Value> handle_message(const ecu::json::Value& msg);

    /// Runs the stdio event loop until EOF.
    int run(std::istream& in, std::ostream& out);

    /// Builds the full 14-tool MCP schema array.
    static ecu::json::Value tool_definitions();

private:
    ecu::json::Value handle_tool_call(const std::string& name,
                                      const ecu::json::Value& args,
                                      bool& is_error);

    std::string client_name_;
    ControlBridge bridge_;
};

}  // namespace ecu::mcp
