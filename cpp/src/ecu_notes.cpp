#include "ecu_notes.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace ecu::notes {
namespace {

using ecu::json::Value;

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string to_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool has_control(std::string_view s) {
    for (unsigned char c : s) {
        if (c < 0x20 || c == 0x7F) return true;
    }
    return false;
}

Value answer(bool ok, const std::string& err, const std::string& app, Value apps) {
    Value v = Value::object();
    v["ok"] = ok;
    if (!err.empty()) v["error"] = err;
    if (!app.empty()) v["app"] = app;
    v["apps"] = std::move(apps);
    v["enabled"] = true;
    return v;
}

}  // namespace

std::string AppNotesStore::default_path() {
    const char* home = std::getenv("HOME");
    std::string dir = std::string(home ? home : "/tmp") + "/.ex-c-use";
    ::mkdir(dir.c_str(), 0700);
    return dir + "/app-notes.json";
}

std::string AppNotesStore::app_key(std::string_view name) {
    std::string k = to_lower(trim(name));
    if (k.size() > 4 && k.compare(k.size() - 4, 4, ".app") == 0) k.resize(k.size() - 4);
    if (k.size() > 4 && k.compare(k.size() - 4, 4, ".exe") == 0) k.resize(k.size() - 4);
    return trim(k);
}

AppNotesStore::AppNotesStore(std::string path)
    : path_(path.empty() ? default_path() : std::move(path)) {}

Value AppNotesStore::load_map() const {
    std::ifstream f(path_);
    if (!f.good()) return Value::object();
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto parsed = ecu::json::parse(content);
    if (!parsed || !parsed->is_object()) return Value::object();
    return *parsed;
}

bool AppNotesStore::save_map(const Value& map, std::string* err_out) const {
    const size_t slash = path_.rfind('/');
    if (slash != std::string::npos) {
        ::mkdir(path_.substr(0, slash).c_str(), 0700);
    }
    const std::string lock_path = path_ + ".lock";
    int lfd = ::open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
    if (lfd >= 0) ::flock(lfd, LOCK_EX);

    const std::string tmp = path_ + ".tmp." + std::to_string(::getpid());
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        if (lfd >= 0) { ::flock(lfd, LOCK_UN); ::close(lfd); }
        if (err_out) *err_out = "无法写入应用备注文件";
        return false;
    }
    std::string wire = ecu::json::dump(map);
    wire.push_back('\n');
    size_t off = 0;
    while (off < wire.size()) {
        ssize_t n = ::write(fd, wire.data() + off, wire.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            ::unlink(tmp.c_str());
            if (lfd >= 0) { ::flock(lfd, LOCK_UN); ::close(lfd); }
            if (err_out) *err_out = "写入应用备注失败";
            return false;
        }
        off += static_cast<size_t>(n);
    }
    ::close(fd);
    ::chmod(tmp.c_str(), 0600);
    ::rename(tmp.c_str(), path_.c_str());
    if (lfd >= 0) { ::flock(lfd, LOCK_UN); ::close(lfd); }
    return true;
}

Value AppNotesStore::list_json() const {
    return answer(true, "", "", load_map());
}

Value AppNotesStore::add(std::string_view app_raw, std::string_view line_raw) {
    const std::string app = trim(app_raw);
    const std::string line = trim(line_raw);
    const std::string key = app_key(app);
    Value map = load_map();
    if (key.empty() || app.size() > kMaxAppName || has_control(app)) {
        return answer(false, "应用名称无效", app, std::move(map));
    }
    if (line.empty() || line.size() > kMaxChars * 4 || has_control(line)) {
        return answer(false, "备注须为单行有效文本", app, std::move(map));
    }
    std::string target_key = app;
    for (const auto& [k, _] : map.as_object()) {
        if (app_key(k) == key) {
            target_key = k;
            break;
        }
    }
    if (!map.contains(target_key) && map.as_object().size() >= kMaxApps) {
        return answer(false, "最多支持为 10 个应用保存备注", app, std::move(map));
    }
    auto& arr = map.contains(target_key) && map[target_key].is_array()
                    ? map[target_key].as_array()
                    : (map[target_key] = Value::array()).as_array();
    if (arr.size() >= kMaxLines) {
        return answer(false, "每个应用最多保存 5 条备注", target_key, std::move(map));
    }
    arr.push_back(line);
    std::string err;
    if (!save_map(map, &err)) {
        return answer(false, err, target_key, std::move(map));
    }
    return answer(true, "", target_key, std::move(map));
}

Value AppNotesStore::remove(std::string_view app_raw) {
    const std::string key = app_key(app_raw);
    Value map = load_map();
    std::string found;
    for (const auto& [k, _] : map.as_object()) {
        if (app_key(k) == key) {
            found = k;
            break;
        }
    }
    if (!found.empty()) {
        map.as_object().erase(found);
        std::string err;
        if (!save_map(map, &err)) {
            return answer(false, err, found, std::move(map));
        }
    }
    return answer(true, "", found.empty() ? std::string(app_raw) : found, std::move(map));
}

std::vector<std::string> AppNotesStore::notes_for(std::string_view app) const {
    const std::string key = app_key(app);
    if (key.empty()) return {};
    Value map = load_map();
    for (const auto& [k, v] : map.as_object()) {
        if (app_key(k) == key && v.is_array()) {
            std::vector<std::string> out;
            for (const auto& item : v.as_array()) {
                if (item.is_string()) out.push_back(item.as_string());
            }
            return out;
        }
    }
    return {};
}

int run_cli(int argc, char** argv) {
    // Expected: ecu-hub notes [--json] list|add|remove [--] [app] [note]
    std::vector<std::string> args;
    bool after_dashdash = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (!after_dashdash && a == "--json") continue;
        if (!after_dashdash && a == "--") {
            after_dashdash = true;
            continue;
        }
        args.push_back(std::move(a));
    }
    AppNotesStore store;
    Value res;
    if (args.empty() || args[0] == "list") {
        res = store.list_json();
    } else if (args[0] == "add" && args.size() >= 3) {
        res = store.add(args[1], args[2]);
    } else if (args[0] == "remove" && args.size() >= 2) {
        res = store.remove(args[1]);
    } else {
        res = answer(false, "用法：ecu-hub notes --json list|add|remove ...", "", store.list_json()["apps"]);
    }
    std::cout << ecu::json::dump(res) << "\n";
    return res.get("ok") && res.get("ok")->as_bool() ? 0 : 1;
}

}  // namespace ecu::notes
