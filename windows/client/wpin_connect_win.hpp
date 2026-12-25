#pragma once

#include <string>
#include <vector>

namespace wpin::client {

struct ClientStatus {
    std::string id;           // "antigravity" | "claude-code" | "codex" | "cursor" | "windsurf" | "vscode" | "dsh" | "gemini-cli"
    std::string display_name; // Localized display name
    std::string config_path;
    bool detected = false;
    bool attached = false;
    bool conflict = false;
    std::string message;
};

/// Discovers supported MCP harness clients on Windows (including Gemini CLI & Antigravity).
std::vector<ClientStatus> discover_clients(const std::string& mcp_exe_path);

/// Attaches or detaches Wingpin (`ex_c_use`) MCP server entry safely with atomic backup.
bool set_client_attached(const std::string& client_id, const std::string& mcp_exe_path, bool attach,
                         std::string& message_out);

}  // namespace wpin::client
