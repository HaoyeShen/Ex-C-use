#include "ecu_notes.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <CoreFoundation/CoreFoundation.h>
#endif
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdlib>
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

// Bound Unicode scalar counts, including non-ASCII text from Settings.
bool valid_text(std::string_view s, size_t limit) {
    if (s.empty() || s.size() > limit * 4) return false;
#ifdef _WIN32
    bool ok = win::valid_note(s);
#else
    auto value = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(s.data()),
                                         s.size(), kCFStringEncodingUTF8, false);
    if (!value) return false;
    const auto range = CFRangeMake(0, CFStringGetLength(value));
    bool ok = !CFStringFindCharacterFromSet(value, CFCharacterSetGetPredefined(kCFCharacterSetControl),
                                            range, 0, nullptr) &&
              !CFStringFindCharacterFromSet(value, CFCharacterSetGetPredefined(kCFCharacterSetNewline),
                                            range, 0, nullptr);
    CFRelease(value);
#endif
    return ok && static_cast<size_t>(std::count_if(s.begin(), s.end(), [](unsigned char c) {
        return (c & 0xc0) != 0x80;
    })) <= limit;
}

#ifdef _WIN32
win::WriterLock writer_lock(const std::string& path) { return win::WriterLock(win::wide(path + ".lock")); }
#else
class File {
public:
    explicit File(int fd) : fd_(fd) {}
    ~File() { if (fd_ >= 0) ::close(fd_); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    int get() const { return fd_; }
    bool regular() const {
        struct stat st{};
        return fd_ >= 0 && ::fstat(fd_, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::getuid();
    }
    bool lock() const {
        if (!regular()) return false;
        while (::flock(fd_, LOCK_EX) != 0) {
            if (errno != EINTR) return false;
        }
        return true;
    }
private:
    int fd_;
};

File writer_lock(const std::string& path) {
    // Serialize the whole read-modify-write across independent Settings/CLI processes.
    return File(::open((path + ".lock").c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
}
#endif
Value answer(bool ok, const std::string& err, const std::string& app, Value apps) {
    Value v = Value::object();
    v["ok"] = ok;
    if (!err.empty()) v["error"] = err;
    if (!app.empty()) v["app"] = app;
    v["apps"] = std::move(apps);
    v["enabled"] = true;
    return v;
}

Value read_error() {
    return answer(false, "无法读取应用备注，文件格式或版本可能不受支持。原文件已保留。", "", Value::object());
}

}  // namespace

std::string AppNotesStore::default_path() {
#ifdef _WIN32
    return win::utf8((win::app_dir() / L"app-notes.json").native());
#else
    const char* home = std::getenv("HOME");
    std::string dir = std::string(home ? home : "/tmp") + "/.ex-c-use";
    ::mkdir(dir.c_str(), 0700);
    return dir + "/app-notes.json";
#endif
}

std::string AppNotesStore::app_key(std::string_view name) {
    std::string k = to_lower(trim(name));
    if (k.size() > 4 && k.compare(k.size() - 4, 4, ".app") == 0) k.resize(k.size() - 4);
    if (k.size() > 4 && k.compare(k.size() - 4, 4, ".exe") == 0) k.resize(k.size() - 4);
    return trim(k);
}

AppNotesStore::AppNotesStore(std::string path)
    : path_(path.empty() ? default_path() : std::move(path)) {}

std::optional<Value> AppNotesStore::load_map() const {
#ifdef _WIN32
    auto bytes = win::read_private(win::wide(path_), 256 * 1024, true);
    if (!bytes) return std::nullopt;
    if (bytes->empty()) return Value::object();
    const auto& content = *bytes;
#else
    File file(::open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (file.get() < 0 && errno == ENOENT) return Value::object();
    if (!file.regular()) return std::nullopt;
    std::string content;
    char buffer[8192];
    for (;;) {
        const auto n = ::read(file.get(), buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || content.size() + static_cast<size_t>(n) > 256 * 1024) return std::nullopt;
        if (!n) break;
        content.append(buffer, static_cast<size_t>(n));
    }
#endif
    auto parsed = ecu::json::parse(content);
    if (!parsed || !parsed->is_object()) return std::nullopt;
    // Support the v1 envelope and the flat table saved by earlier native versions.
    // Merely listing or using a note must never rewrite an existing file.
    const Value* apps = &*parsed;
    if (auto nested = parsed->get("apps"); nested && nested->is_object()) {
        if (auto version = parsed->get("version"); version && *version != Value(1)) return std::nullopt;
        apps = nested;
    }
    if (apps->as_object().size() > kMaxApps) return std::nullopt;
    for (const auto& [name, lines] : apps->as_object()) {
        if (app_key(name).empty() || !valid_text(name, kMaxAppName) ||
            !lines.is_array() || lines.as_array().size() > kMaxLines) return std::nullopt;
        for (const auto& line : lines.as_array()) {
            if (!line.is_string() || !valid_text(line.as_string(), kMaxChars)) return std::nullopt;
        }
    }
    return *apps;
}

bool AppNotesStore::save_map(const Value& map, std::string* err_out) const {
    Value document = Value::object();
    document["version"] = 1;
    document["apps"] = map;
    std::string wire = ecu::json::dump(document);
    wire.push_back('\n');
#ifdef _WIN32
    if (!win::atomic_write(win::wide(path_), wire)) {
        *err_out = "保存应用备注失败，原文件已保留。";
        return false;
    }
#else
    std::string tmp = path_ + ".tmp.XXXXXXXX";
    File file(::mkstemp(tmp.data()));
    if (file.get() < 0) {
        *err_out = "无法写入应用备注文件";
        return false;
    }
    size_t off = 0;
    while (off < wire.size()) {
        ssize_t n = ::write(file.get(), wire.data() + off, wire.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        off += static_cast<size_t>(n);
    }
    if (off != wire.size() || ::fsync(file.get()) != 0 || ::rename(tmp.c_str(), path_.c_str()) != 0) {
        ::unlink(tmp.c_str());
        *err_out = "保存应用备注失败，原文件已保留。";
        return false;
    }
#endif
    return true;
}

Value AppNotesStore::list_json() const {
    auto map = load_map();
    return map ? answer(true, "", "", std::move(*map)) : read_error();
}

Value AppNotesStore::add(std::string_view app_raw, std::string_view line_raw) {
    const std::string app = trim(app_raw);
    const std::string line = trim(line_raw);
    const std::string key = app_key(app);
    const auto lock = writer_lock(path_);
    if (!lock.lock()) return answer(false, "无法锁定应用备注文件", "", Value::object());
    auto current = load_map();
    if (!current) return read_error();
    Value map = *current;
    if (key.empty() || !valid_text(app, kMaxAppName)) {
        return answer(false, "应用名称无效", app, std::move(map));
    }
    if (!valid_text(line, kMaxChars)) {
        return answer(false, "备注须为单行有效文本，最多 200 个字符", app, std::move(map));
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
    if (std::find(arr.begin(), arr.end(), Value(line)) != arr.end()) {
        return answer(true, "", target_key, std::move(map));
    }
    if (arr.size() >= kMaxLines) {
        return answer(false, "每个应用最多保存 5 条备注", target_key, std::move(map));
    }
    arr.push_back(line);
    std::string err;
    if (!save_map(map, &err)) {
        return answer(false, err, target_key, std::move(*current));
    }
    return answer(true, "", target_key, std::move(map));
}

Value AppNotesStore::remove(std::string_view app_raw) {
    const std::string key = app_key(app_raw);
    const auto lock = writer_lock(path_);
    if (!lock.lock()) return answer(false, "无法锁定应用备注文件", "", Value::object());
    auto current = load_map();
    if (!current) return read_error();
    Value map = *current;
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
            return answer(false, err, found, std::move(*current));
        }
    }
    return answer(true, "", found.empty() ? std::string(app_raw) : found, std::move(map));
}

std::vector<std::string> AppNotesStore::notes_for(std::string_view app) const {
    const std::string key = app_key(app);
    if (key.empty()) return {};
    auto map = load_map();
    if (!map) return {};
    for (const auto& [k, v] : map->as_object()) {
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
    for (int i = 0; i < argc; ++i) {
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
    if (args.empty() || (args.size() == 1 && args[0] == "list")) {
        res = store.list_json();
    } else if (args[0] == "add" && args.size() == 3) {
        res = store.add(args[1], args[2]);
    } else if (args[0] == "remove" && args.size() == 2) {
        res = store.remove(args[1]);
    } else {
        res = answer(false, "用法：ecu-hub notes --json list|add|remove ...", "", store.list_json()["apps"]);
    }
    std::cout << ecu::json::dump(res) << "\n";
    return res.get("ok") && res.get("ok")->as_bool() ? 0 : 1;
}

}  // namespace ecu::notes
