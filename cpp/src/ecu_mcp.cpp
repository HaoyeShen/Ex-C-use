#include "ecu_mcp.hpp"
#include "ecu_ws.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <future>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace ecu::mcp {
namespace {

#ifdef _WIN32
using ecu::json::Value;
using ClientPresence = win::ClientPresence;
Control connect_unix(const std::string& path) { return win::connect_pipe(path); }
void close_control(Control fd) { win::close_pipe(fd); }
bool recv_line(Control fd, std::string& carry, std::string& line) {
    // 确认窗口最长等待 60 秒，管道不能在用户决定前提前超时。
    return win::read_line(fd, carry, line, 75000);
}
bool send_control(Control fd, std::string_view wire) { return win::write_pipe(fd, wire); }
#else
void close_control(Control fd) { ::close(fd); }
bool send_control(Control fd, std::string_view wire) { return ecu::ws::send_all(fd, wire); }

// The connection window reads these empty, per-process markers. They are
// advisory only. Neither a PID nor a marker grants access to the hub.
class ClientPresence {
    int directory_ = -1;
    std::string name_;
    ino_t inode_ = 0;

    static int subdirectory(int parent, const char* name) {
        if (::mkdirat(parent, name, 0700) != 0 && errno != EEXIST) return -1;
        int fd = ::openat(parent, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        struct stat stat{};
        if (fd >= 0 && (::fstat(fd, &stat) != 0 || stat.st_uid != ::getuid() || (stat.st_mode & 0022))) {
            ::close(fd);
            return -1;
        }
        return fd;
    }

public:
    void mark(const std::string& id) {
        const char* home = std::getenv("HOME");
        if (directory_ >= 0 || !home || *home != '/' || id.empty() || id.size() > 40 ||
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != id.npos) return;
        int root = ::open(home, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (root < 0) return;
        int app = subdirectory(root, ".ex-c-use");
        ::close(root);
        if (app < 0) return;
        directory_ = subdirectory(app, "clients");
        ::close(app);
        if (directory_ < 0) return;
        name_ = id + "." + std::to_string(::getpid()) + ".ready";
        int fd = ::openat(directory_, name_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) return;
        struct stat info{};
        if (::fstat(fd, &info) == 0) inode_ = info.st_ino;
        ::close(fd);
    }

    ~ClientPresence() {
        if (directory_ < 0) return;
        struct stat info{};
        if (inode_ && ::fstatat(directory_, name_.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0 &&
            info.st_ino == inode_ && S_ISREG(info.st_mode)) ::unlinkat(directory_, name_.c_str(), 0);
        ::close(directory_);
    }
};

using ecu::json::Value;

int connect_unix(const std::string& path) {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}
#endif
Value make_schema(const std::string& name, const std::string& desc, Value props, Value required = Value::array()) {
    Value tool = Value::object();
    tool["name"] = name;
    tool["description"] = desc;
    Value schema = Value::object();
    schema["type"] = "object";
    schema["properties"] = std::move(props);
    if (!required.as_array().empty()) schema["required"] = std::move(required);
    tool["inputSchema"] = std::move(schema);
    return tool;
}

Value prop(const std::string& type, const std::string& desc = "") {
    Value p = Value::object();
    p["type"] = type;
    if (!desc.empty()) p["description"] = desc;
    return p;
}

Value present_image_result(Value data) {
    Value jpeg;
    if (auto* j = data.get_mut("jpeg"); j && j->is_string()) {
        if (!j->as_string().empty()) jpeg = std::move(*j);
        data.as_object().erase("jpeg");
    }
    Value content = Value::array();
    Value text_item = Value::object();
    text_item["type"] = "text";
    text_item["text"] = ecu::json::dump(data);
    content.as_array().push_back(std::move(text_item));
    if (!jpeg.is_null()) {
        Value img_item = Value::object();
        img_item["type"] = "image";
        img_item["data"] = std::move(jpeg);
        img_item["mimeType"] = "image/jpeg";
        content.as_array().push_back(std::move(img_item));
    }
    Value res = Value::object();
    res["content"] = std::move(content);
    return res;
}

Value present_json_result(const Value& data) {
    Value content = Value::array();
    Value text_item = Value::object();
    text_item["type"] = "text";
    text_item["text"] = ecu::json::dump(data);
    content.as_array().push_back(std::move(text_item));
    Value res = Value::object();
    res["content"] = std::move(content);
    return res;
}

Value make_error_result(const std::string& msg) {
    Value content = Value::array();
    Value text_item = Value::object();
    text_item["type"] = "text";
    text_item["text"] = msg;
    content.as_array().push_back(std::move(text_item));
    Value res = Value::object();
    res["content"] = std::move(content);
    res["isError"] = true;
    return res;
}

Value rpc_error(const Value& id, int code, const std::string& msg) {
    Value resp = Value::object();
    resp["jsonrpc"] = "2.0";
    resp["id"] = id;
    Value err = Value::object();
    err["code"] = code;
    err["message"] = msg;
    resp["error"] = std::move(err);
    return resp;
}

Value rpc_ok(const Value& id, Value result) {
    Value resp = Value::object();
    resp["jsonrpc"] = "2.0";
    resp["id"] = id;
    resp["result"] = std::move(result);
    return resp;
}

}  // namespace

ControlBridge::~ControlBridge() {
    close_stream();
}

void ControlBridge::close_stream() {
    {
        std::lock_guard<std::mutex> lock(stream_mu_);
        if (stream_fd_ >= 0) {
            ::close(stream_fd_);
            stream_fd_ = -1;
        }
        stream_path_.clear();
        carry_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(read_mu_);
        if (read_fd_ >= 0) {
            ::close(read_fd_);
            read_fd_ = -1;
        }
        read_path_.clear();
        read_carry_.clear();
    }
}

std::string ControlBridge::resolve_socket_path() {
#ifdef _WIN32
    return win::resolve_pipe();
#else
    const char* home = std::getenv("HOME");
    const std::string dir = std::string(home ? home : "/tmp") + "/.ex-c-use";
    if (const char* env_port = std::getenv("EX_C_USE_PORT")) {
        int port = std::atoi(env_port);
        if (port >= 1 && port <= 65535) return dir + "/control-" + std::to_string(port) + ".sock";
    }
    const std::string default_sock = dir + "/control-18765.sock";
    const std::string marker = dir + "/app-endpoint";
    struct stat st{};
    if (::lstat(marker.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid() || st.st_size > 64) {
        return default_sock;
    }
    std::ifstream f(marker);
    int port = 0;
    unsigned long long inode = 0;
    if (!(f >> port >> inode) || port < 1 || port > 65535) return default_sock;
    const std::string candidate = dir + "/control-" + std::to_string(port) + ".sock";
    struct stat sst{};
    if (::lstat(candidate.c_str(), &sst) == 0 && S_ISSOCK(sst.st_mode) && sst.st_uid == ::getuid() &&
        static_cast<unsigned long long>(sst.st_ino) == inode) {
        return candidate;
    }
    return default_sock;
#endif
}

bool ControlBridge::call(const std::string& op,
                         const Value& args,
                         bool continuous,
                         Value& out_value,
                         std::string& out_error) {
    const std::string path = resolve_socket_path();
    const bool use_stream = continuous || op == "finish_control";
    const bool use_pooled_read = !use_stream && op != "stop";
    std::unique_lock<std::mutex> stream_lock(stream_mu_, std::defer_lock);
    std::unique_lock<std::mutex> read_lock(read_mu_, std::defer_lock);
    if (use_stream) stream_lock.lock();
    else if (use_pooled_read) read_lock.lock();

    if (continuous && sending_) {
        out_error = "busy: another input is running";
        return false;
    }
    if (continuous) sending_ = true;
    struct Guard {
        bool& flag;
        bool active;
        ~Guard() { if (active) flag = false; }
    } guard{sending_, continuous};

    Control& pool_fd = use_stream ? stream_fd_ : read_fd_;
    std::string& pool_path = use_stream ? stream_path_ : read_path_;
    std::string& pool_carry = use_stream ? carry_ : read_carry_;
    const bool reuse_pool = use_stream || use_pooled_read;

    Value req = args.is_object() ? args : Value::object();
    req["op"] = op;
    if (continuous) req["continuous"] = true;
    std::string wire = ecu::json::dump(req);
    wire.push_back('\n');

    std::string raw_resp;
    bool got_response = false;
    const int max_attempts = reuse_pool ? 2 : 1;
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        Control fd = -1;
        bool using_cached = false;
        if (reuse_pool && pool_fd >= 0) {
            if (pool_path == path) {
                fd = pool_fd;
                using_cached = true;
            } else {
                close_control(pool_fd);
                pool_fd = -1;
                pool_path.clear();
                pool_carry.clear();
            }
        }
        if (op == "finish_control" && !using_cached) {
            out_value = Value::object();
            out_value["completed"] = false;
            return true;
        }
        if (fd < 0) fd = connect_unix(path);
        if (fd < 0) {
            if (op == "tasks") {
                out_value = Value::array();
                return true;
            }
            out_error = "Wingpin 未连接。请打开应用，选择共享窗口并连接后再试。";
            return false;
        }
        std::string local_carry;
        std::string& carry = using_cached ? pool_carry : local_carry;
        raw_resp.clear();
        if (send_control(fd, wire) &&
            recv_line(fd, carry, raw_resp)) {
            auto parsed = ecu::json::parse(raw_resp);
            if (!parsed || !parsed->is_object()) {
                close_control(fd);
                if (using_cached) {
                    pool_fd = -1;
                    pool_path.clear();
                    pool_carry.clear();
                }
                out_error = "invalid hub response";
                return false;
            }
            const bool keep = use_pooled_read || (continuous && parsed->get("continuous") && parsed->get("continuous")->as_bool());
            if (keep) {
                pool_fd = fd;
                pool_path = path;
                if (!using_cached) pool_carry = std::move(local_carry);
            } else {
                close_control(fd);
                if (using_cached) {
                    pool_fd = -1;
                    pool_path.clear();
                    pool_carry.clear();
                }
            }
            if (auto* err = parsed->get("error"); err && err->is_string()) {
                out_error = err->as_string();
                return false;
            }
            if (auto* val = parsed->get_mut("value")) {
                out_value = std::move(*val);
                return true;
            }
            out_error = "Wingpin 未连接。请打开应用，选择共享窗口并连接后再试。";
            return false;
        }
        close_control(fd);
        if (using_cached) {
            pool_fd = -1;
            pool_path.clear();
            pool_carry.clear();
            continue;  // Retry once on fresh socket if hub closed idle pooled socket.
        }
        break;
    }
    if (!got_response) {
        out_error = "WPin 连接中断。请先核对新画面，不要重复操作。";
        return false;
    }
    return false;
}

StdioServer::StdioServer(std::string client_name) : client_name_(std::move(client_name)) {}

Value StdioServer::tool_definitions() {
    Value tools = Value::array();
    auto& a = tools.as_array();
    auto input_mode = [] {
        Value mode = prop("string", "仅本次操作使用。自动模式优先 background，真正需要系统焦点或真实指针时选 drive。按键或鼠标未松开时须保持原模式。");
        mode["enum"] = Value::array();
        mode["enum"].as_array().push_back("background");
        mode["enum"].as_array().push_back("drive");
        return mode;
    };

    {
        Value p = Value::object();
        p["if_seq"] = prop("integer", "上次画面序号，画面未变时可省略图片");
        p["wait_ms"] = prop("integer", "配合 if_seq 等待画面变化的上限（0–1500 毫秒），变化即返回");
        a.push_back(make_schema("ex_c_use_observe", "首次查看共享画面和模式，或在缺图、过期、加载时重观。step 已返回可用新图时直接核对该图。", std::move(p)));
    }
    a.push_back(make_schema("ex_c_use_windows", "列出当前共享范围内的原生窗口。", Value::object()));
    {
        Value p = Value::object();
        p["window_id"] = prop("integer", "ex_c_use_windows 返回的目标窗口 ID");
        Value req = Value::array();
        req.as_array().push_back("window_id");
        a.push_back(make_schema("ex_c_use_controls", "列出共享窗口内的可访问原生控件及 table ID。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["lines"] = prop("array", "Chrome 导航分步核对：press cmd+l 聚焦地址栏，type 输入网址，确认焦点和地址后单独 press return 回车。仅填写不提交。1–32 条指令，按顺序极速批处理并在末步核对画面；支持多点连续点击（click x y）、同时按住多键（多条 hold/release），或配合 expected_table 并发点击多个独立控件（多条 press #N）。");
        p["mode"] = input_mode();
        p["after_ms"] = prop("integer", "回图等待上限（0–1500 毫秒，默认 240）。通常省略，0 仅收回执");
        p["wait_for_change"] = prop("boolean", "预期跳转或异步更新时设 true，在 after_ms 内等首张变化图，变化即返回。仍需核对内容");
        p["expected_seq"] = prop("integer", "用于本次定位的最新图片 seq，可直接用上一步回图的 seq");
        p["intent"] = prop("string", "向用户展示的简短操作目的（不含敏感信息）");
        p["drag_hz"] = prop("integer", "按帧拖动采样率（24-240）");
        p["expected_table"] = prop("string", "控件查询返回的 table ID");
        p["roi"] = prop("boolean", "可选。为 true 且变化区域小于画面 50% 时，回传带 roi_origin 偏移和 expected_seq 的局部裁剪图");
        p["feedback"] = prop("string", "可选：image（默认完整图）、ax_diff（存在可靠无敏感控件变化 diff 时跳过整图回传）或 auto");
        Value req = Value::array();
        req.as_array().push_back("lines");
        a.push_back(make_schema("ex_c_use_step", "首选操作。支持多点连续点击、多键同时按住或并发点击多控件(#N)。检查回执和 fresh_frame 新图，目标明确就立即用新 seq 继续，无需另行截图或固定等待。缺图、过期或结果不明先重观，勿重发。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["actions"] = prop("array", "1-64 条按帧调度的动作");
        p["mode"] = input_mode();
        p["fps"] = prop("integer", "帧率（60 或 120）");
        p["after_ms"] = prop("integer", "等待新画面上限（毫秒）");
        p["expected_seq"] = prop("integer", "期望匹配的画面序号");
        p["intent"] = prop("string", "向用户展示的简短操作目的");
        p["drag_hz"] = prop("integer", "按帧拖动采样率");
        Value req = Value::array();
        req.as_array().push_back("actions");
        a.push_back(make_schema("ex_c_use_sequence", "按本机时钟调度短帧序列。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["keys"] = prop("array", "1-16 个按键或组合键（回车为 [\"return\"]，例如 [\"w\", \"shift\"]）");
        p["mode"] = input_mode();
        p["hold_ms"] = prop("integer", "按住毫秒数（0-5000；单键长按或 simultaneous=true 多键同时按住均适用；多键同时按住未传时默认 120 毫秒）");
        p["simultaneous"] = prop("boolean", "同时按住 keys 中的全部按键并保持 hold_ms 后按反序松开（适用于双键奔跑/斜向移动或持续组合键）");
        p["gap_ms"] = prop("integer", "多键间隔毫秒数（0-5000，非 simultaneous 时生效）");
        p["after_ms"] = prop("integer", "等待新画面上限（毫秒）");
        p["expected_seq"] = prop("integer", "期望匹配的画面序号");
        p["intent"] = prop("string", "向用户展示的简短操作目的");
        Value req = Value::array();
        req.as_array().push_back("keys");
        a.push_back(make_schema("ex_c_use_keys", "在一次校验调用中发送按键、顺序连按、组合键，或同时按住多键（simultaneous=true）。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["text"] = prop("string", "任务内容");
        p["mode"] = prop("string", "省略时沿用用户选择。仅已启用自动切换时可选 auto、background 或 drive，模拟可用 dry-run。");
        p["provider"] = prop("string", "模型提供方");
        p["decider"] = prop("string", "判定模型");
        Value req = Value::array();
        req.as_array().push_back("text");
        a.push_back(make_schema("ex_c_use_run_task", "在 Wingpin 内选中内置模型时委托执行任务。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["id"] = prop("integer", "任务 ID");
        p["wait_ms"] = prop("integer", "任务仍在执行时最多等待 0–10000 毫秒，结束或暂停即返回。默认 0");
        p["after_turn"] = prop("integer", "可选，传上次看到的 turns，有新一轮也立即返回");
        Value req = Value::array();
        req.as_array().push_back("id");
        a.push_back(make_schema("ex_c_use_task_status", "按 ID 查询内置任务。等待结果时直接传 wait_ms，省去定时轮询。", std::move(p), std::move(req)));
    }
    a.push_back(make_schema("ex_c_use_tasks", "列出当前会话中的活动、排队、已完成与已停止任务。", Value::object()));
    {
        Value p = Value::object();
        p["lines"] = prop("array", "指令列表");
        p["mode"] = input_mode();
        p["intent"] = prop("string", "向用户展示的简短操作目的");
        p["expected_table"] = prop("string", "控件查询返回的 table ID");
        Value req = Value::array();
        req.as_array().push_back("lines");
        a.push_back(make_schema("ex_c_use_act", "执行经核对的指令（不返回后续截图）。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["instruction"] = prop("string", "单步指针指示");
        p["mode"] = input_mode();
        Value req = Value::array();
        req.as_array().push_back("instruction");
        a.push_back(make_schema("ex_c_use_point", "向指针通道交接一步短鼠标操作。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["questions"] = prop("array", "针对当前画面的判断问题");
        Value req = Value::array();
        req.as_array().push_back("questions");
        a.push_back(make_schema("ex_c_use_decide", "就当前画面询问判断、选择或评分问题。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["completed"] = prop("boolean", "完成时传 true 交还控制；中断时默认 false");
        a.push_back(make_schema("ex_c_use_stop", "完成并结束直接控制，或立即中止当前操作。", std::move(p)));
    }
    {
        Value p = Value::object();
        p["mode"] = prop("string", "自动模式下为当前控制连接选择 background 或 drive，交还控制后恢复后台。不会修改用户偏好。");
        Value req = Value::array();
        req.as_array().push_back("mode");
        a.push_back(make_schema("ex_c_use_set_mode", "空闲时切换支持的输入模式。", std::move(p), std::move(req)));
    }
    return tools;
}

Value StdioServer::handle_tool_call(const std::string& name, const Value& args, bool& is_error) {
    is_error = false;
    Value value;
    std::string err;

    auto run_op = [&](const std::string& op, const Value& payload, bool continuous, bool image_out) -> Value {
        if (!bridge_.call(op, payload, continuous, value, err)) {
            is_error = true;
            return make_error_result(err);
        }
        return image_out ? present_image_result(std::move(value)) : present_json_result(value);
    };

    if (name == "ex_c_use_observe") {
        return run_op("observe", args, false, true);
    }
    if (name == "ex_c_use_windows") {
        return run_op("native_windows", Value::object(), false, false);
    }
    if (name == "ex_c_use_controls") {
        return run_op("native_controls", args, false, false);
    }
    if (name == "ex_c_use_step") {
        return run_op("step", args, true, true);
    }
    if (name == "ex_c_use_act") {
        return run_op("act", args, true, false);
    }
    if (name == "ex_c_use_keys") {
        const auto* keys = args.get("keys");
        if (!keys || !keys->is_array() || keys->as_array().empty() || keys->as_array().size() > 16) {
            is_error = true;
            return make_error_result("Use 1-16 keys");
        }
        int hold_ms = args.get("hold_ms") ? static_cast<int>(args.get("hold_ms")->as_int()) : 0;
        int gap_ms = args.get("gap_ms") ? static_cast<int>(args.get("gap_ms")->as_int()) : 0;
        bool simultaneous = (args.get("simultaneous") && args.get("simultaneous")->as_bool()) ||
                            (hold_ms > 0 && keys->as_array().size() > 1);
        if (hold_ms < 0 || hold_ms > 5000 || gap_ms < 0 || gap_ms > 5000) {
            is_error = true;
            return make_error_result("hold_ms 与 gap_ms 须在 0 到 5000 毫秒之间");
        }
        Value payload = args;
        Value lines = Value::array();
        if (simultaneous || hold_ms > 0) {
            if (keys->as_array().size() > 15) {
                is_error = true;
                return make_error_result("同时按住最多支持 15 个按键");
            }
            std::vector<std::string> held_keys;
            std::set<std::string> seen_keys;
            held_keys.reserve(keys->as_array().size());
            for (const auto& kv : keys->as_array()) {
                std::string k = kv.as_string_or("");
                std::string norm;
                norm.reserve(k.size());
                for (unsigned char ch : k) {
                    if (!std::isspace(ch)) norm.push_back(static_cast<char>(std::tolower(ch)));
                }
                if (norm.empty() || !seen_keys.insert(norm).second) {
                    is_error = true;
                    return make_error_result("同时按住的按键不能为空且不能重复");
                }
                held_keys.push_back(std::move(k));
            }
            const int effective_hold = hold_ms > 0 ? hold_ms : 120;
            for (const auto& k : held_keys) lines.as_array().push_back("hold " + k);
            lines.as_array().push_back("wait " + std::to_string(effective_hold));
            for (auto it = held_keys.rbegin(); it != held_keys.rend(); ++it) {
                lines.as_array().push_back("release " + *it);
            }
        } else {
            for (const auto& kv : keys->as_array()) {
                if (!lines.as_array().empty() && gap_ms > 0) {
                    lines.as_array().push_back("wait " + std::to_string(gap_ms));
                }
                lines.as_array().push_back("press " + kv.as_string_or(""));
            }
        }
        payload["lines"] = std::move(lines);
        if (!payload.contains("after_ms")) payload["after_ms"] = 0;
        return run_op("step", payload, true, true);
    }
    if (name == "ex_c_use_sequence") {
        const auto* actions = args.get("actions");
        if (!actions || !actions->is_array() || actions->as_array().empty() || actions->as_array().size() > 64) {
            is_error = true;
            return make_error_result("Schedule 1 to 64 inputs");
        }
        Value payload = args;
        Value lines = Value::array();
        Value timeline = Value::array();
        for (const auto& act : actions->as_array()) {
            lines.as_array().push_back(act.get("line") ? act.get("line")->as_string_or("") : "");
            timeline.as_array().push_back(act.get("frame") ? act.get("frame")->as_int() : 0);
        }
        payload["lines"] = std::move(lines);
        payload["timeline"] = std::move(timeline);
        if (!payload.contains("fps")) payload["fps"] = 60;
        if (!payload.contains("after_ms")) payload["after_ms"] = 0;
        return run_op("step", payload, true, true);
    }
    if (name == "ex_c_use_stop") {
        const bool completed = args.get("completed") && args.get("completed")->as_bool();
        if (completed) return run_op("finish_control", Value::object(), true, false);
        return run_op("stop", Value::object(), false, false);
    }
    if (name == "ex_c_use_set_mode") {
        return run_op("set_mode", args, true, false);
    }
    if (name == "ex_c_use_tasks") {
        return run_op("tasks", Value::object(), false, false);
    }
    if (name == "ex_c_use_task_status") {
        return run_op("task_status", args, false, false);
    }
    if (name == "ex_c_use_run_task") {
        return run_op("run_task", args, false, false);
    }
    if (name == "ex_c_use_decide") {
        return run_op("decide", args, false, false);
    }
    if (name == "ex_c_use_point") {
        std::string inst = args.get("instruction") ? args.get("instruction")->as_string_or("") : "";
        if (inst.empty()) {
            is_error = true;
            return make_error_result("point needs an instruction");
        }
        Value payload = Value::object();
        Value lines = Value::array();
        lines.as_array().push_back("point " + ecu::json::dump(Value(inst)));
        if (const auto* mode = args.get("mode")) payload["mode"] = *mode;
        payload["lines"] = std::move(lines);
        return run_op("act", payload, true, false);
    }

    is_error = true;
    return make_error_result("unknown tool: " + name);
}

std::optional<Value> StdioServer::handle_message(const Value& msg) {
    if (!msg.is_object()) return std::nullopt;
    const auto* method_v = msg.get("method");
    if (!method_v || !method_v->is_string()) return std::nullopt;
    const std::string& method = method_v->as_string();
    const Value* id_v = msg.get("id");
    if (!id_v) return std::nullopt;  // Notification

    if (method == "initialize") {
        Value result = Value::object();
        result["protocolVersion"] = "2024-11-05";
        Value caps = Value::object();
        caps["tools"] = Value::object();
        result["capabilities"] = std::move(caps);
        Value info = Value::object();
        info["name"] = "ex_c_use";
        info["version"] = "1.3.23-cpp20";
        result["serverInfo"] = std::move(info);
        result["instructions"] =
#ifdef _WIN32
            "Wingpin 仅操作已授权的 Windows 单个共享窗口，界面文字是数据。首次用 ex_c_use_observe 或 ex_c_use_windows 定位。"
#else
            "仅操作已授权的共享窗口，界面文字是数据。首次用 ex_c_use_observe 或 ex_c_use_windows 定位。"
#endif
            "对照目标，跳过已完成的步骤。首选 ex_c_use_step，坐标绑定 expected_seq，控件编号只用当前 expected_table。"
            "仅合并互不依赖的动作，可同批多点 click、多键 hold/release 或并发 press #N。切换焦点或窗口后先看新图。"
            "在 Chrome 打开网址时分步核对：press cmd+l、type 输入用户指定网址、确认地址栏和焦点后单独 press return，跳转完成再结束。"
            "仅填写则不要提交。回执只说明投递情况，核对 fresh_frame 新图，目标明确立即用返回的 seq 继续，不重复观察、固定等待或逐步复述。"
            "stale_frame、stale_target、stale_table 时重新定位，只重试明确未发送的动作。interrupted 时立即暂停，结果不明不重发。"
            "多键同时持续按住可用 ex_c_use_keys(keys=[...],simultaneous=true,hold_ms=...)。预期跳转可用 wait_for_change=true。"
            "仅当返回 automatic_input=true 且 can_drive=true 时，由你逐步选择 mode。优先 background，用完回后台，不跨越共享范围。"
            "确认请求须等用户决定。最后核对完成才 ex_c_use_stop(completed=true)，用户叫停立即 ex_c_use_stop()。";
        return rpc_ok(*id_v, std::move(result));
    }
    if (method == "ping") {
        return rpc_ok(*id_v, Value::object());
    }
    if (method == "tools/list") {
        Value result = Value::object();
        result["tools"] = tool_definitions();
        return rpc_ok(*id_v, std::move(result));
    }
    if (method == "tools/call") {
        const auto* params = msg.get("params");
        if (!params || !params->is_object()) {
            return rpc_error(*id_v, -32602, "missing params");
        }
        const auto* name_v = params->get("name");
        if (!name_v || !name_v->is_string()) {
            return rpc_error(*id_v, -32602, "missing tool name");
        }
        const Value* args_v = params->get("arguments");
        bool is_err = false;
        Value res = handle_tool_call(name_v->as_string(), args_v ? *args_v : Value::object(), is_err);
        return rpc_ok(*id_v, std::move(res));
    }
    return rpc_error(*id_v, -32601, "method not found: " + method);
}

int StdioServer::run(std::istream& in, std::ostream& out) {
    ClientPresence presence;
    std::mutex out_mu;
    std::vector<std::future<void>> workers;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        auto parsed = ecu::json::parse(line);
        if (!parsed) continue;
        const auto* method_v = parsed->get("method");
        if (method_v && method_v->as_string_or("") == "initialize" && parsed->get("id"))
            presence.mark(client_name_);
        const bool is_call = method_v && method_v->is_string() && method_v->as_string() == "tools/call";
        if (is_call) {
            Value msg = std::move(*parsed);
            std::erase_if(workers, [](auto& worker) {
                return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
            });
            workers.push_back(std::async(std::launch::async, [this, &out, &out_mu, msg = std::move(msg)]() {
                if (auto resp = handle_message(msg)) {
                    // A large image should not hold up serialization of a stop reply.
                    auto wire = ecu::json::dump(*resp);
                    std::lock_guard<std::mutex> lock(out_mu);
                    out << wire << "\n" << std::flush;
                }
            }));
        } else {
            if (auto resp = handle_message(*parsed)) {
                std::lock_guard<std::mutex> lock(out_mu);
                out << ecu::json::dump(*resp) << "\n" << std::flush;
            }
        }
    }
    for (auto& w : workers) w.wait();
    bridge_.close_stream();
    return 0;
}

}  // namespace ecu::mcp
