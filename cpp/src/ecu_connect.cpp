#include "ecu_connect.hpp"
#include "ecu_json.hpp"
#include "ecu_profile.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <libproc.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>

namespace ecu::connect {
namespace {
namespace fs = std::filesystem;
using std::string;
using std::string_view;
using std::vector;
using json::Value;

const fs::path target = "/Applications/Wingpin.app";
const fs::path support = "Library/Application Support";
const fs::path codex_api = support / "Codex API Key";
const fs::path claude = support / "Claude";
const fs::path profiles = ".dsh/profiles";
const fs::path gemini = ".gemini/config";
const fs::path codex_binary = "Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex";
const std::map<string, fs::path> configs = {
    {"codex", ".codex/config.toml"}, {"codex-key", codex_api / "config.toml"},
    {"claude-code", ".claude.json"}, {"claude", claude / "claude_desktop_config.json"},
    {"deepseek", profiles / "desktop/cordis.patch.yml"}, {"antigravity", gemini / "mcp_config.json"},
    {"gemini", ".gemini/settings.json"}, {"vscode", support / "Code/User/mcp.json"}
};
const std::map<string, fs::path> skills = {
    {"codex", ".codex/skills"}, {"codex-key", codex_api / "skills"}, {"claude-code", ".claude/skills"},
    {"deepseek", ".dsh/skills"}, {"antigravity", gemini / "skills"}, {"gemini", ".gemini/skills"}
};

void require(bool ok) {
    if (!ok) throw std::runtime_error("接入校验失败。");
}

bool stock_skill(const string& rel, const string& data) {
    static const std::set<string> known = {
        "d5b5fdd2eadab34b1b06ca207e4006115c5e4a22f1305cfd348a621c7aa09899",
        "8da8cc0981510b4473c6e1872dcda022d0d2e7580ef0ac5f9531d5b5c62f2c58",
        "b54bace0a60193fa6854505d526e9f60845b98c486bfa9ddb41da727a6e7c131",
        "ff59cc5c1becb35c050b21602359929eae9fff2e6343b3c7accd7ee002dd66b3",
        "518a06a22ed7a6a632b5fe3bb3fe7ddc72f50bc88531d8e2d56063a930af2844", // 1.3.17
        "ee4de2a61ac80ff179fbb82165ed8a7d45291ff5f3ac6bf9a84c46f0a7850b61", // 1.3.19 (22)
        "9535b3cc19f0c16b85cc42dd8baba267e9d766d5be1a49743b98cc1538865a05"  // 1.3.19 (23)
    };
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(data.data(), static_cast<CC_LONG>(data.size()), hash);
    string hex;
    for (unsigned char c : hash) {
        constexpr auto digits = "0123456789abcdef";
        hex += digits[c >> 4];
        hex += digits[c & 15];
    }
    // Only recognize the exact vendor-supplied metadata. The new name
    // must not turn a user-edited skill into a replaceable one.
    if (rel == "agents/openai.yaml") {
        return hex == "6d2997783a29244b7c3cc247fb0b33225665e73b11533f4805b5f74453256817"; // 1.3.20
    }
    return rel == "SKILL.md" && known.contains(hex);
}

bool directory(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec);
}

bool regular(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

// Lookup only the supported bundle names and executables. Discovery never
// runs a client, loads its code, or treats a leftover config as an install.
struct Discovery {
    const fs::path& home;
    bool system_paths = true;

    fs::path application(const string& name) const {
        for (const auto& folder : {home / "Applications", fs::path("/Applications")}) {
            if (!system_paths && folder == "/Applications") continue;
            auto bundle = folder / (name + ".app");
            if (regular(bundle / "Contents/Info.plist")) return bundle;
        }
        return {};
    }

    vector<fs::path> command_paths() const {
        vector<fs::path> paths = {home / ".local/bin", home / ".npm-global/bin",
                                  home / ".bun/bin", home / ".volta/bin", home / ".claude/local"};
        if (system_paths) {
            paths.emplace_back("/opt/homebrew/bin");
            paths.emplace_back("/usr/local/bin");
        }
        std::error_code ec;
        const fs::directory_iterator end;
        for (fs::directory_iterator it(home / ".nvm/versions/node", ec); !ec && it != end; it.increment(ec))
            paths.push_back(it->path() / "bin");
        return paths;
    }
};

struct Client {
    string id;
    string title;
    fs::path icon;
    string planner;
    string variant;
};

vector<Client> candidates(Discovery discovery, bool include_profiles = false) {
    const auto& home = discovery.home;
    const auto paths = discovery.command_paths();
    auto app = [&](const string& name) { return discovery.application(name); };
    auto executable = [&](const string& command) {
        return std::any_of(paths.begin(), paths.end(), [&](const fs::path& folder) {
            const auto file = folder / command;
            return regular(file) && ::access(file.c_str(), X_OK) == 0;
        });
    };
    auto profile = [&](const string& id) { return include_profiles && regular(home / configs.at(id)); };
    vector<Client> rows;
    const auto gpt = app("ChatGPT"), codex = app("Codex"), key = app("Codex API Key");
    const auto desktop = app("Claude"), dsh = app("DeepSeek Harness");
    const auto google = app("Antigravity"), code = app("Visual Studio Code"), ollama = app("Ollama");
    const bool cli = executable("codex") || (!gpt.empty() && regular(gpt / codex_binary));
    if (!codex.empty() || cli || profile("codex"))
        rows.push_back({"codex", "Codex", codex.empty() ? gpt : codex, cli ? "ChatGPT plan" : "", "标准版"});
    if (!key.empty() || profile("codex-key")) {
        const bool nested = !key.empty() && regular(key / "Contents/Resources/ChatGPT.app" / codex_binary);
        rows.push_back({"codex-key", "Codex API Key", key, nested ? "Codex API Key" : "", ""});
    }
    const bool cc = executable("claude");
    if (cc || ((!desktop.empty() || include_profiles) && directory(home / claude / "claude-code-sessions")) ||
        profile("claude-code"))
        rows.push_back({"claude-code", "Claude Code", desktop, cc ? "Claude Code" : "", cc ? "CLI" : "桌面版"});
    if (!desktop.empty() || profile("claude"))
        rows.push_back({"claude", "Claude Desktop", desktop, "", ""});
    const bool has_dsh = executable("dsh") || (!dsh.empty() && regular(dsh / "Contents/Resources/runtime/cli/bin/dsh"));
    if (!dsh.empty() || (include_profiles && directory(home / profiles)) || has_dsh)
        rows.push_back({"deepseek", "DeepSeek Harness", dsh, has_dsh ? "DeepSeek Harness" : "", ""});
    if (!google.empty() || profile("antigravity"))
        rows.push_back({"antigravity", "Antigravity", google, "", ""});
    const bool has_gemini = executable("gemini");
    if (has_gemini || profile("gemini"))
        rows.push_back({"gemini", "Gemini CLI", "", has_gemini ? "Gemini CLI" : "", has_gemini ? "CLI" : "配置"});
    if (!code.empty() || profile("vscode")) rows.push_back({"vscode", "VS Code", code, "", ""});
    if (!ollama.empty() || executable("ollama")) rows.push_back({"ollama", "Ollama", ollama, "Local", "本机"});
    return rows;
}

vector<fs::path> config_paths(const fs::path& home, const string& client) {
    if (client == "deepseek") {
        vector<fs::path> result;
        for (auto profile : {"desktop", "web"}) {
            if (directory(home / profiles / profile)) result.push_back(profiles / profile / "cordis.patch.yml");
        }
        if (!result.empty()) return result;
    }
    return {configs.at(client)};
}

struct Plan {
    bool registered = true;
    bool skill = true;
    vector<Change> changes;
    void add(const fs::path& name, File before, std::optional<string> data) {
        if (!data && !before) return;
        if (data && before && *data == before->data) return;
        File after;
        if (data) after = Snapshot{std::move(*data), before ? before->mode & 0600U : 0600U};
        changes.push_back({name, std::move(before), std::move(after)});
    }
};

struct Connector {
    fs::path home;
    fs::path app;
    fs::path resources;
    fs::path sibling_mcp{};

    Plan plan(const string& client, bool remove = false) const {
        Plan out;
        for (const auto& file : config_paths(home, client)) {
            auto raw = read_profile(home, file);
            auto patch = patch_config(client, app, raw ? raw->data : "", remove);
            out.registered &= patch.registered;
            if (raw || !patch.text.empty()) out.add(file, std::move(raw), std::move(patch.text));
        }
        if (!skills.contains(client)) return out;
        for (const string rel : {"SKILL.md", "agents/openai.yaml"}) {
            if (rel != "SKILL.md" && !client.starts_with("codex")) continue;
            const auto dest = skills.at(client) / "ex-c-use" / rel;
            const auto source = resources / "Skills/ex-c-use" / rel;
            std::ifstream input(source, std::ios::binary);
            require(input.good() && regular(source));
            const string data(std::istreambuf_iterator<char>{input}, {});
            require(!data.empty() && !input.bad());
            auto raw = read_profile(home, dest);
            if (raw && raw->data != data) require(stock_skill(rel, raw->data));
            out.skill &= raw && raw->data == data;
            out.add(dest, std::move(raw), remove ? std::nullopt : std::optional(data));
        }
        return out;
    }

    void apply(const vector<string>& clients, bool remove = false) const {
        vector<Change> edits;
        for (const auto& client : clients) {
            auto p = plan(client, remove);
            edits.insert(edits.end(), std::make_move_iterator(p.changes.begin()), std::make_move_iterator(p.changes.end()));
        }
        commit(home, edits);
    }

    int connect_defaults() const {
        vector<string> clients;
        for (const auto* client : {"codex", "codex-key"}) {
            if (regular(home / configs.at(client))) clients.emplace_back(client);
        }
        if (clients.empty()) return 4;
        apply(clients);
        return 0;
    }

    bool loaded(const string& client) const {
        for (const auto* folder : {".ex-c-use/clients", ".c-use-archive/clients"}) {
            std::error_code ec;
            for (const auto& file : fs::directory_iterator(home / folder, ec)) {
                auto name = file.path().filename().string();
                if (!name.starts_with(client + ".") || !name.ends_with(".ready")) continue;
                pid_t pid = 0;
                auto end = name.data() + name.size() - 6;
                const auto [p, error] = std::from_chars(name.data() + client.size() + 1, end, pid);
                struct stat st{};
                if (error != std::errc{} || p != end || pid <= 1 || ::lstat(file.path().c_str(), &st) != 0 ||
                    !S_ISREG(st.st_mode) || st.st_uid != ::getuid() || ::kill(pid, 0) != 0) continue;
                // A stale marker may name a reused PID or a still-running
                // bridge from an older install. Neither is this connection.
                std::array<char, PROC_PIDPATHINFO_MAXSIZE> binary{};
                if (::proc_pidpath(pid, binary.data(), static_cast<uint32_t>(binary.size())) <= 0) continue;
                const fs::path live(binary.data());
                // A signed staging copy runs its own sibling during verification.
                // In an installed bundle these two paths are identical.
                if (live == app / "Contents/MacOS/ecu-mcp" ||
                    (!sibling_mcp.empty() && live == sibling_mcp)) return true;
            }
        }
        return false;
    }

    Value inventory(bool system_paths = true) const {
        Value rows = Value::array();
        for (const auto& client : candidates({home, system_paths})) {
            string status = "unsupported";
            if (configs.contains(client.id)) {
                try {
                    const auto p = plan(client.id);
                    status = "available";
                    if (p.registered) status = !p.skill ? "partial" : loaded(client.id) ? "loaded" : "configured";
                } catch (const std::exception&) {
                    status = "conflict";
                }
            }
            rows.as_array().emplace_back(Value::Object{
                {"id", client.id}, {"title", client.title}, {"icon", client.icon.string()},
                {"planner", client.planner}, {"variant", client.variant}, {"state", status},
                {"hasSkill", skills.contains(client.id)}
            });
        }
        return rows;
    }
};

void fixture(const fs::path& path, const string& data) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << data;
    out.close();
    require(out.good());
}

template<typename Operation>
void must_refuse(Operation op) {
    try {
        op();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("接入演练未能拒绝冲突。");
}

void rehearse(const fs::path& app, const fs::path& resources) {
    char tmp[] = "/private/tmp/ecu-connect.XXXXXX";
    require(::mkdtemp(tmp) != nullptr);
    struct Cleanup {
        fs::path folder;
        ~Cleanup() { std::error_code ec; fs::remove_all(folder, ec); }
    } cleanup{tmp};
    // Empty -> install -> remove -> reinstall, without inspecting system
    // applications or executing the synthetic CLI. No profile may be written.
    const auto isolated = fs::path(tmp) / "inventory";
    const Connector inventory{isolated, app, resources};
    const auto configs_only = isolated / configs.at("codex");
    fixture(isolated / ".ex-c-use/clients" / ("codex." + std::to_string(::getpid()) + ".ready"), "");
    require(!inventory.loaded("codex"));
    fixture(configs_only, "# preserved\n");
    fixture(isolated / "Applications/Unknown Harness.app/Contents/Info.plist", "fixture");
    fixture(isolated / "Applications/Togedoc Harness.app/Contents/Info.plist", "fixture");
    require(inventory.inventory(false).as_array().empty());
    const auto codex_app = isolated / "Applications/Codex.app/Contents/Info.plist";
    fixture(codex_app, "fixture");
    auto current = inventory.inventory(false);
    require(current.as_array().size() == 1 && current.as_array()[0].get("id")->as_string() == "codex");
    const auto command = isolated / ".local/bin/gemini";
    fixture(command, "#!/bin/sh\nexit 1\n");
    require(inventory.inventory(false).as_array().size() == 1);
    require(::chmod(command.c_str(), 0700) == 0);
    require(inventory.inventory(false).as_array().size() == 2);
    fs::remove(codex_app);
    current = inventory.inventory(false);
    require(current.as_array().size() == 1 && current.as_array()[0].get("id")->as_string() == "gemini");
    require(!fs::exists(isolated / configs.at("gemini")) && !fs::exists(isolated / skills.at("codex")));
    fs::remove(command);
    require(inventory.inventory(false).as_array().empty());
    require(read_profile(isolated, configs.at("codex"))->data == "# preserved\n");
    fixture(codex_app, "fixture");
    require(inventory.inventory(false).as_array().size() == 1);
    Connector c{tmp, app, resources};
    fs::create_directories(c.home / profiles / "desktop");
    fs::create_directories(c.home / profiles / "web");
    std::map<fs::path, string> originals;
    vector<string> all;
    for (const auto& [id, config] : configs) {
        all.push_back(id);
        for (const auto& path : config_paths(c.home, id)) {
            auto& text = originals[path];
            if (id.starts_with("codex")) text = "# 原设置\n[mcp_servers.other]\ncommand = \"unchanged\"\n";
            else if (id == "deepseek") text = path == config ? "# 用户\n[]\n" : "- id: example\n  disabled: true\n";
            else text = R"({"原设置":123456789123456789001,"mcpServers":{"other":{"command":"keep"}}})";
            fixture(c.home / path, text);
        }
    }
    c.apply(all);
    for (const auto& id : all) {
        const auto p = c.plan(id);
        require(p.registered && p.skill && p.changes.empty());
    }
    c.apply(all);
    c.apply(all, true);
    for (const auto& [file, text] : originals) require(read_profile(c.home, file)->data == text);

    auto codex = configs.at("codex");
    auto key = configs.at("codex-key");
    fixture(c.home / key, "[mcp_servers.ex_c_use]\ncommand = 'other'\n");
    must_refuse([&] { c.connect_defaults(); });
    require(read_profile(c.home, codex)->data == originals.at(codex));

    auto legacy = configs.at("antigravity");
    fixture(c.home / legacy, R"({"keep":1,"mcpServers":{"ex_c_use":{"command":"/Applications/C-use Archive.app/Contents/Resources/brain/python/bin/python3","args":["-I","-B","-m","c_use_archive","mcp","--client","antigravity"]}}})");
    c.apply({"antigravity"});
    require(c.plan("antigravity").registered);
    c.apply({"antigravity"}, true);
    require(read_profile(c.home, legacy)->data == "{\"keep\":1}");
    // Repoint a recognized 1.3.20 installation without touching unrelated entries.
    fixture(c.home / legacy, R"({"keep":1,"mcpServers":{"ex_c_use":{"command":"/Applications/Ex C-use.app/Contents/MacOS/ecu-mcp","args":["--client","antigravity"]}}})");
    c.apply({"antigravity"});
    require(c.plan("antigravity").registered);
    require(read_profile(c.home, legacy)->data.find("Ex C-use.app") == string::npos);
    c.apply({"antigravity"}, true);
    require(read_profile(c.home, legacy)->data == "{\"keep\":1}");
    const auto meta = skills.at("codex") / "ex-c-use/agents/openai.yaml";
    fixture(c.home / meta, "interface:\n  display_name: \"fixture\"\n");
    for (bool remove : {true, false}) must_refuse([&] { c.apply({"codex"}, remove); });
    require(read_profile(c.home, meta)->data == "interface:\n  display_name: \"fixture\"\n");
    fs::remove(c.home / meta);  // dispose only of the fixture created above
    const auto custom = skills.at("claude-code") / "ex-c-use/SKILL.md";
    fixture(c.home / custom, "个人技能");
    for (bool remove : {true, false}) must_refuse([&] { c.apply({"claude-code"}, remove); });
    require(read_profile(c.home, custom)->data == "个人技能");

    fixture(c.home / legacy, "{\"mcpServers\":{},\"mcpServers\":{}}");
    must_refuse([&] { c.apply({"antigravity"}); });
    const auto sentinel = c.home / "sentinel";
    fixture(sentinel, "keep");
    fs::remove(c.home / legacy);
    fs::create_symlink(sentinel, c.home / legacy);
    must_refuse([&] { c.apply({"antigravity"}); });
    fs::remove(c.home / legacy);
    fs::create_hard_link(sentinel, c.home / legacy);
    must_refuse([&] { c.apply({"antigravity"}); });
    fs::remove(c.home / legacy);
    require(read_profile(c.home, "sentinel")->data == "keep");

    auto changes = c.plan("codex").changes;
    require(changes.size() > 1);
    fixture(c.home / changes[1].relative, "并发编辑");
    must_refuse([&] { commit(c.home, changes); });
    require(read_profile(c.home, codex) == changes.front().before);
    require(read_profile(c.home, changes[1].relative)->data == "并发编辑");
}
}  // namespace

int run(const fs::path& executable, int argc, char** argv) {
    const auto app = executable.parent_path().parent_path().parent_path();
    const bool source_tree = executable.parent_path().filename() == "build";
    const auto resources = app / (source_tree ? "app/Resources" : "Contents/Resources");
    if (argc == 1 && string_view(argv[0]) == "--rehearse" && app != target) {
        rehearse(app, resources);
        std::cout << "通过：八种客户端接入、重复运行、迁移、断开、冲突和回滚演练。\n";
        return 0;
    }
    const char* home = std::getenv("HOME");
    require(home && *home && fs::path(home).is_absolute());
    const Connector c{home, target, resources, executable.parent_path() / "ecu-mcp"};
    if (argc == 1 && string_view(argv[0]) == "--inventory") {
        std::cout << json::dump(c.inventory()) << "\n";
        return 0;
    }
    if (app != target || !regular(target / "Contents/MacOS/ecu-mcp")) return 2;
    if (argc == 1 && string_view(argv[0]) == "--connect") return c.connect_defaults();
    if (argc == 2 && (string_view(argv[0]) == "--connect" || string_view(argv[0]) == "--disconnect")) {
        const string id(argv[1]);
        if (!configs.contains(id)) return 2;
        const auto available = candidates({home}, string_view(argv[0]) == "--disconnect");
        if (std::none_of(available.begin(), available.end(), [&](const Client& row) { return row.id == id; })) return 4;
        c.apply({id}, string_view(argv[0]) == "--disconnect");
        return 0;
    }
    return 2;
}
}  // namespace ecu::connect
