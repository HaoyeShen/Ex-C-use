#include "wpin_connect_win.hpp"

#ifdef _WIN32

#include "ecu_json.hpp"
#include "ecu_win.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace wpin::client {
namespace {

struct Spec {
    const char* id;
    const char* label;
    bool is_toml;
    const char* key_path; // JSON object path ("mcpServers" or "servers")
    fs::path (*resolve_cfg)();
};

fs::path home_dir() {
    const auto p = ecu::win::environment("USERPROFILE");
    return p.empty() ? fs::path(L"C:\\") : fs::path(ecu::win::wide(p));
}

fs::path appdata_dir() {
    const auto p = ecu::win::environment("APPDATA");
    return p.empty() ? (home_dir() / L"AppData" / L"Roaming") : fs::path(ecu::win::wide(p));
}

fs::path cfg_antigravity() { return home_dir() / L".gemini" / L"antigravity" / L"mcp_config.json"; }
fs::path cfg_claude() { return home_dir() / L".claude.json"; }
fs::path cfg_codex() { return home_dir() / L".codex" / L"config.toml"; }
fs::path cfg_cursor() { return home_dir() / L".cursor" / L"mcp.json"; }
fs::path cfg_windsurf() { return home_dir() / L".codeium" / L"windsurf" / L"mcp_config.json"; }
fs::path cfg_vscode() { return appdata_dir() / L"Code" / L"User" / L"mcp.json"; }
fs::path cfg_dsh() { return home_dir() / L".dsh" / L"mcp.json"; }
fs::path cfg_gemini() { return home_dir() / L".gemini" / L"settings.json"; }

const Spec kSpecs[] = {
    {"antigravity", "Antigravity", false, "mcpServers", cfg_antigravity},
    {"claude-code", "Claude Code", false, "mcpServers", cfg_claude},
    {"codex", "Codex", true, "mcp_servers", cfg_codex},
    {"cursor", "Cursor", false, "mcpServers", cfg_cursor},
    {"windsurf", "Windsurf", false, "mcpServers", cfg_windsurf},
    {"vscode", "VS Code", false, "servers", cfg_vscode},
    {"dsh", "DeepSeek Harness", false, "mcpServers", cfg_dsh},
    {"gemini-cli", "Gemini CLI", false, "mcpServers", cfg_gemini},
};

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::ostringstream oss;
    oss << f.rdbuf();
    return oss.str();
}

const Spec* find_spec(const std::string& id) {
    for (const auto& s : kSpecs) {
        if (id == s.id) return &s;
    }
    return nullptr;
}

std::string normalize_slash(std::string s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\\') c = '/';
        if (c == '/' && !out.empty() && out.back() == '/') continue;
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

}  // namespace

std::vector<ClientStatus> discover_clients(const std::string& mcp_exe_path) {
    std::vector<ClientStatus> out;
    const std::string want_exe = normalize_slash(mcp_exe_path);
    for (const auto& s : kSpecs) {
        ClientStatus st;
        st.id = s.id;
        st.display_name = s.label;
        const fs::path cfg = s.resolve_cfg();
        st.config_path = ecu::win::utf8(cfg.native());
        std::error_code ec;
        st.detected = fs::exists(cfg, ec) || fs::exists(cfg.parent_path(), ec);
        if (fs::exists(cfg, ec)) {
            const std::string raw = read_text(cfg);
            if (s.is_toml) {
                if (raw.find("ex_c_use") != std::string::npos) {
                    st.attached = true;
                    // Collapse JSON/TOML escaped double backslashes before normalizing.
                    std::string unesc;
                    for (size_t i = 0; i < raw.size(); ++i) {
                        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\\') { unesc.push_back('/'); ++i; }
                        else unesc.push_back(raw[i]);
                    }
                    const std::string norm = normalize_slash(unesc);
                    if (!want_exe.empty() && norm.find(want_exe) == std::string::npos) {
                        st.conflict = true;
                        st.message = "配置冲突";
                    } else {
                        st.message = "已接入";
                    }
                } else {
                    st.message = "可接入";
                }
            } else {
                auto parsed = ecu::json::parse(raw);
                const auto* servers = (parsed && parsed->is_object()) ? parsed->get(s.key_path) : nullptr;
                const auto* entry = (servers && servers->is_object()) ? servers->get("ex_c_use") : nullptr;
                if (entry && entry->is_object()) {
                    st.attached = true;
                    const auto* cmdv = entry->get("command");
                    const std::string cmd = (cmdv && cmdv->is_string()) ? normalize_slash(cmdv->as_string()) : "";
                    if (!want_exe.empty() && cmd != want_exe) {
                        st.conflict = true;
                        st.message = "配置冲突";
                    } else {
                        st.message = "已接入";
                    }
                } else {
                    st.message = "可接入";
                }
            }
        } else {
            st.message = st.detected ? "待创建配置" : "未检测到";
        }
        out.push_back(std::move(st));
    }
    return out;
}

bool set_client_attached(const std::string& client_id, const std::string& mcp_exe_path, bool attach,
                         std::string& message_out) {
    const Spec* s = find_spec(client_id);
    if (!s) {
        message_out = "未知客户端标识";
        return false;
    }
    const fs::path cfg = s->resolve_cfg();
    std::error_code ec;
    fs::create_directories(cfg.parent_path(), ec);

    const std::string raw = read_text(cfg);
    if (s->is_toml) {
        const std::string begin = "# ex_c_use begin";
        const std::string end = "# ex_c_use end";
        std::string next = raw;
        if (const size_t b = next.find(begin); b != std::string::npos) {
            const size_t e = next.find(end, b);
            if (e != std::string::npos) {
                next.erase(b, (e + end.size()) - b);
            }
        }
        if (attach) {
            std::ostringstream oss;
            oss << "\n" << begin << "\n[mcp_servers.ex_c_use]\ncommand = "
                << ecu::json::dump(ecu::json::Value(mcp_exe_path))
                << "\nargs = [\"--client\", \"" << s->id << "\"]\nstartup_timeout_sec = 25\n"
                << end << "\n";
            next += oss.str();
        }
        if (!ecu::win::atomic_write(cfg, next)) {
            message_out = "写入配置失败";
            return false;
        }
        message_out = attach ? "已接入" : "已断开";
        return true;
    }

    ecu::json::Value root = ecu::json::Value::object();
    if (!raw.empty()) {
        auto parsed = ecu::json::parse(raw);
        if (!parsed || !parsed->is_object()) {
            message_out = "配置文件 JSON 格式无法解析，已拒绝覆盖";
            return false;
        }
        root = std::move(*parsed);
    }
    if (!root.get(s->key_path) || !root.get(s->key_path)->is_object()) {
        root[s->key_path] = ecu::json::Value::object();
    }
    auto& map = root.get_mut(s->key_path)->as_object();
    if (attach) {
        ecu::json::Value entry = ecu::json::Value::object();
        if (client_id == "vscode" || client_id == "claude-code") entry["type"] = "stdio";
        entry["command"] = mcp_exe_path;
        ecu::json::Value args = ecu::json::Value::array();
        args.as_array().push_back("--client");
        args.as_array().push_back(s->id);
        entry["args"] = std::move(args);
        map["ex_c_use"] = std::move(entry);
    } else {
        map.erase("ex_c_use");
    }
    if (!ecu::win::atomic_write(cfg, ecu::json::dump(root) + "\n")) {
        message_out = "写入配置失败";
        return false;
    }
    message_out = attach ? "已接入" : "已断开";
    return true;
}

}  // namespace wpin::client

#endif
