#include "ecu_connect.hpp"
#include "ecu_json.hpp"
#include "tomlplusplus/toml.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <CoreFoundation/CoreFoundation.h>
#endif
#include <algorithm>
#include <array>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace ecu::connect {
namespace {
using json::Value;
using std::string;
using std::string_view;
using std::filesystem::path;
constexpr string_view server = "ex_c_use";
constexpr string_view marker = "Wingpin";
constexpr string_view legacy_marker = "Ex C-use";
constexpr string_view old_marker = "C-use Archive";

void require(bool ok) {
    if (!ok) throw std::runtime_error("客户端配置格式不明确或存在同名配置。");
}

struct Entry {
    string command;
    std::vector<string> args;
    bool typed;

    string arguments() const {
        string result;
        for (const auto& arg : args) {
            if (!result.empty()) result += ", ";
            result += json::dump(arg);
        }
        return "[" + result + "]";
    }

    Value json_entry() const {
        Value entry = Value::object();
        entry["command"] = command;
        entry["args"] = Value::Array(args.begin(), args.end());
        if (typed) entry["type"] = "stdio";
        return entry;
    }

    string block(string_view name, bool yaml) const {
        const string label(name);
        const auto cmd = json::dump(command);
        string body;
        if (yaml) {
            body = "- id: mcp-manager\n  config:\n    servers:\n      ex_c_use:\n"
                   "        transport: stdio\n        command: " + cmd + "\n        args: " + arguments();
        } else {
            body = "[mcp_servers.ex_c_use]\ncommand = " + cmd + "\nargs = " + arguments() +
                   "\nstartup_timeout_sec = 25";
        }
        return "\n# " + label + " begin\n" + body + "\n# " + label + " end\n";
    }
};

std::vector<Entry> allowed_entries(string_view client, const path& app) {
    const bool typed = client == "claude-code" || client == "vscode";
    const std::vector<string> args{"--client", string(client)};
    std::vector<Entry> entries;
#ifdef _WIN32
    require(app.is_absolute());
    entries.push_back({win::utf8((app / L"ecu-mcp.exe").native()), args, typed});
#else
    for (const auto& root : {app, path("/Applications/Wingpin.app"), path("/Applications/Ex C-use.app"), path("/Applications/C-use Archive.app")}) {
        for (const auto* name : {"ecu-mcp", "cua-mcp"}) {
            entries.push_back({(root / "Contents/MacOS" / name).string(), args, typed});
        }
        for (const auto* module : {"ex_c_use", "c_use_archive"}) {
            entries.push_back({(root / "Contents/Resources/brain/python/bin/python3").string(),
                               {"-I", "-B", "-m", module, "mcp", "--client", string(client)}, typed});
        }
    }
#endif
    return entries;
}

string add_member(string text, bool empty, const string& name, const Value& value) {
    size_t end = text.find_last_not_of(" \t\r\n");
    require(end != string::npos && text[end] == '}');
    text.insert(end, (empty ? "" : ",") + json::dump(name) + ":" + json::dump(value));
    return text;
}

void remove_member(string& text, const json::MemberSpan& span) {
    size_t start = span.key_start, end = span.end;
    const auto previous = text.find_last_not_of(" \t\r\n", start - 1);
    const auto next = text.find_first_not_of(" \t\r\n", end);
    if (previous != string::npos && text[previous] == ',') start = previous;
    else if (next != string::npos && text[next] == ',') end = next + 1;
    text.erase(start, end - start);
}

Patch change_json(const string& original, const std::vector<Entry>& allowed, string section, bool remove) {
    string text = original.empty() ? "{}\n" : original;
    json::MemberSpans root_spans;
    auto root = json::parse_settings(text, root_spans);
    require(root.has_value());
    const auto* servers = root->get(section);
    require(!servers || servers->is_object());
    const auto* current = servers ? servers->get(server) : nullptr;
    const Value wanted = allowed.front().json_entry();
    if (current) {
        if (!remove && *current == wanted) return {original, true};
        require(std::any_of(allowed.begin(), allowed.end(), [&](const Entry& e) { return *current == e.json_entry(); }));
    } else if (remove) {
        return {original, false};
    }

    if (!servers) {
        text = add_member(text, root_spans.empty(), section, Value::Object{{string(server), wanted}});
    } else {
        const auto& span = root_spans.at(section);
        if (remove && servers->as_object().size() == 1) {
            remove_member(text, span);
        } else {
            string body = text.substr(span.value_start, span.end - span.value_start);
            json::MemberSpans fields;
            require(json::parse_settings(body, fields).has_value());
            if (!current) {
                body = add_member(body, fields.empty(), string(server), wanted);
            } else {
                const auto& field = fields.at(string(server));
                if (remove) remove_member(body, field);
                else body.replace(field.value_start, field.end - field.value_start, json::dump(wanted));
            }
            text.replace(span.value_start, span.end - span.value_start, body);
        }
    }
    if (remove) {
        auto& entries = (*root)[section].as_object();
        entries.erase(string(server));
        if (entries.empty()) root->as_object().erase(section);
    } else {
        (*root)[section][string(server)] = wanted;
    }
    require(json::parse_settings(text, root_spans) == root);
    return {text, remove};
}

bool matches(const toml::table& table, const Entry& entry) {
    const auto* args = table["args"].as_array();
    if (table.size() != 3 || table["command"] != entry.command ||
        table["startup_timeout_sec"] != 25 || !args || args->size() != entry.args.size()) return false;
    for (size_t i = 0; i < args->size(); ++i) {
        if ((*args)[i].value<string_view>() != entry.args[i]) return false;
    }
    return true;
}

// Editors sometimes reformat a managed TOML table. Only remove it if it
// parses by itself and the rest of the file retains every unrelated value.
string strip_table(const string& text, const toml::table& current, const Entry& entry) {
    for (const auto label : {marker, legacy_marker, old_marker}) {
        const string block = entry.block(label, false);
        if (auto at = text.find(block); at != string::npos) {
            return string(text).erase(at, block.size());
        }
    }
    const string header = "[mcp_servers.ex_c_use]";
    size_t start = text.find(header);
    require(start != string::npos && (start == 0 || text[start - 1] == '\n'));
    size_t end = text.find("\n[", start + header.size());
    end = end == string::npos ? text.size() : end + 1;
    const auto part = toml::parse(text.substr(start, end - start));
    const auto* only = part["mcp_servers"][server].as_table();
    require(only && *only == current && part.size() == 1 && part["mcp_servers"].as_table()->size() == 1);
    // Keep standalone comments and spacing beyond the final value.
    size_t last_line = 1;
    for (const auto& [key, node] : *only) {
        last_line = std::max(last_line, size_t(node.source().end.line));
    }
    size_t cut = start;
    for (size_t line = 0; line < last_line; ++line) {
        size_t newline = text.find('\n', cut);
        cut = newline == string::npos ? text.size() : newline + 1;
    }
    require(cut <= end);
    return string(text).erase(start, cut - start);
}

Patch change_toml(const string& original, const std::vector<Entry>& allowed, bool remove) {
    auto before = toml::parse(original);
    require(!before.contains("mcp_servers") || before["mcp_servers"].is_table());
    const auto* current = before["mcp_servers"][server].as_table();
    require(!before["mcp_servers"][server] || current);
    string text = original;
    if (current) {
        const auto found = std::find_if(allowed.begin(), allowed.end(),
                                       [&](const Entry& e) { return matches(*current, e); });
        require(found != allowed.end());
        if (found == allowed.begin() && !remove) return {original, true};
        text = strip_table(text, *current, *found);
        before["mcp_servers"].as_table()->erase(server);
    } else if (remove) {
        return {original, false};
    }
    if (!remove) text += allowed.front().block(marker, false);
    auto after = toml::parse(text);
    if (!remove) {
        const auto* added = after["mcp_servers"][server].as_table();
        require(added && matches(*added, allowed.front()));
        after["mcp_servers"].as_table()->erase(server);
    }
    for (auto* root : {&before, &after}) {
        if (auto* servers = (*root)["mcp_servers"].as_table(); servers && servers->empty())
            root->erase("mcp_servers");
    }
    require(before == after);
    return {text, remove};
}

void replace_once(string& text, const string& from, const string& to) {
    if (auto pos = text.find(from); pos != string::npos) text.replace(pos, from.size(), to);
}

// DSH supports executable YAML tags. Treat its patch as opaque text.
Patch change_yaml(const string& original, const std::vector<Entry>& allowed, bool remove) {
    const auto block = allowed.front().block(marker, true);
    string text = original;
    for (const auto& entry : allowed) {
        for (const auto label : {marker, legacy_marker, old_marker}) {
            const auto previous = entry.block(label, true);
            auto at = text.find(previous);
            if (at == string::npos) continue;
            text.erase(at, previous.size());
            require(text.find(server) == string::npos);
            if (remove) {
                replace_once(text, "# C-use Archive empty-list", "[]");
                replace_once(text, "# Ex C-use empty-list", "[]");
                replace_once(text, "# Wingpin empty-list", "[]");
                return {text, true};
            }
            if (previous == block) return {original, true};
            replace_once(text, "# C-use Archive empty-list", "# Wingpin empty-list");
            replace_once(text, "# Ex C-use empty-list", "# Wingpin empty-list");
            return {text + block, false};
        }
    }
    require(text.find(server) == string::npos && text.find("# Wingpin begin") == string::npos &&
            text.find("# Ex C-use begin") == string::npos &&
            text.find("# C-use Archive begin") == string::npos);
    if (remove) return {original, false};
    static const std::regex managed(R"(\b(mcp-manager|mcp|servers)\b['"]?\s*(:|$|#))", std::regex::icase);
    std::istringstream lines(text);
    bool first = true, empty_list = false;
    for (string line; std::getline(lines, line);) {
        const auto start = line.find_first_not_of(" \t\r");
        if (start == string::npos || line[start] == '#') continue;
        if (first && line == "[]") empty_list = true;
        else {
            require(!empty_list && (!first || line.starts_with("- ")));
            require(!line.starts_with("---") && !line.starts_with("...") && !line.starts_with("[") &&
                    !std::regex_search(line, managed));
        }
        first = false;
    }
    if (empty_list) {
        auto at = text.starts_with("[]") ? 0 : text.find("\n[]") + 1;
        text.replace(at, 2, "# Wingpin empty-list");
    }
    return {text + block, false};
}
}  // namespace

Patch patch_config(string_view client, const path& app, const string& text, bool remove) {
#ifdef _WIN32
    require(text.find('\0') == string::npos);
    (void)win::wide(text);
#else
    auto* utf8 = CFStringCreateWithBytesNoCopy(nullptr, reinterpret_cast<const UInt8*>(text.data()),
                                               text.size(), kCFStringEncodingUTF8, false, kCFAllocatorNull);
    require(utf8 != nullptr);
    CFRelease(utf8);
#endif
    const auto entries = allowed_entries(client, app);
    if (client == "codex" || client == "codex-key") return change_toml(text, entries, remove);
    if (client == "deepseek") return change_yaml(text, entries, remove);
    return change_json(text, entries, client == "vscode" ? "servers" : "mcpServers", remove);
}
}  // namespace ecu::connect
