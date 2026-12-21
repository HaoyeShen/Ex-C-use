#include "ecu_mcp.hpp"
#include "ecu_ws.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <poll.h>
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

bool recv_line(int fd, std::string& carry, std::string& line, int timeout_ms = 15000) {
    while (true) {
        size_t nl = carry.find('\n');
        if (nl != std::string::npos) {
            line = carry.substr(0, nl);
            carry.erase(0, nl + 1);
            return true;
        }
        struct pollfd pfd{fd, POLLIN, 0};
        if (::poll(&pfd, 1, timeout_ms) <= 0) return false;
        char buf[16384];
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        carry.append(buf, static_cast<size_t>(n));
        if (carry.size() > 32 * 1024 * 1024) return false;
    }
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
    std::string jpeg;
    if (auto* j = data.get("jpeg"); j && j->is_string()) {
        jpeg = j->as_string();
        data.as_object().erase("jpeg");
    }
    Value content = Value::array();
    Value text_item = Value::object();
    text_item["type"] = "text";
    text_item["text"] = ecu::json::dump(data);
    content.as_array().push_back(std::move(text_item));
    if (!jpeg.empty()) {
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
    std::lock_guard<std::mutex> lock(stream_mu_);
    if (stream_fd_ >= 0) {
        close_control(stream_fd_);
        stream_fd_ = -1;
    }
    stream_path_.clear();
    carry_.clear();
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
    std::unique_lock<std::mutex> stream_lock(stream_mu_, std::defer_lock);
    if (use_stream) stream_lock.lock();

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

    Control fd = -1;
    bool using_cached = false;
    if (continuous && stream_fd_ >= 0) {
        if (stream_path_ == path) {
            fd = stream_fd_;
            using_cached = true;
        } else {
            if (stream_fd_ >= 0) {
                close_control(stream_fd_);
                stream_fd_ = -1;
            }
            stream_path_.clear();
            carry_.clear();
        }
    }
    if (op == "finish_control" && !using_cached) {
        out_value = Value::object();
        out_value["completed"] = false;
        return true;
    }
    if (fd < 0) {
        fd = connect_unix(path);
    }
    if (fd < 0) {
        if (op == "tasks") {
            out_value = Value::array();
            return true;
        }
        out_error = "Ex C-use 未连接。请打开应用，选择共享窗口并连接后再试。";
        return false;
    }

    Value req = args.is_object() ? args : Value::object();
    req["op"] = op;
    if (continuous) req["continuous"] = true;
    std::string wire = ecu::json::dump(req);
    wire.push_back('\n');

    std::string local_carry;
    std::string& carry = using_cached ? carry_ : local_carry;
    std::string raw_resp;

    if (!send_control(fd, wire) || !recv_line(fd, carry, raw_resp)) {
        close_control(fd);
        if (using_cached) {
            stream_fd_ = -1;
            stream_path_.clear();
            carry_.clear();
        }
        out_error = "ECU 连接中断。请先核对新画面，不要重复操作。";
        return false;
    }

    auto parsed = ecu::json::parse(raw_resp);
    if (!parsed || !parsed->is_object()) {
        close_control(fd);
        if (using_cached) {
            stream_fd_ = -1;
            stream_path_.clear();
            carry_.clear();
        }
        out_error = "invalid hub response";
        return false;
    }

    const bool keep = continuous && parsed->get("continuous") && parsed->get("continuous")->as_bool();
    if (keep) {
        stream_fd_ = fd;
        stream_path_ = path;
        if (!using_cached) carry_ = std::move(local_carry);
    } else {
        close_control(fd);
        if (using_cached) {
            stream_fd_ = -1;
            stream_path_.clear();
            carry_.clear();
        }
    }

    if (auto* err = parsed->get("error"); err && err->is_string()) {
        out_error = err->as_string();
        return false;
    }
    if (auto* val = parsed->get("value")) {
        out_value = *val;
        return true;
    }
    out_error = "Ex C-use 未连接。请打开应用，选择共享窗口并连接后再试。";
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
        a.push_back(make_schema("ex_c_use_observe", "查看共享桌面画面、序号和当前模式。", std::move(p)));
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
        p["lines"] = prop("array", "1-32 条指令");
        p["mode"] = input_mode();
        p["after_ms"] = prop("integer", "等待新画面上限（毫秒，0-1500）");
        p["expected_seq"] = prop("integer", "期望匹配的画面序号");
        p["intent"] = prop("string", "向用户展示的简短操作目的（不含敏感信息）");
        p["drag_hz"] = prop("integer", "按帧拖动采样率（24-240）");
        p["expected_table"] = prop("string", "控件查询返回的 table ID");
        Value req = Value::array();
        req.as_array().push_back("lines");
        a.push_back(make_schema("ex_c_use_step", "执行一次经核对的桌面操作并返回后续画面。", std::move(p), std::move(req)));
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
        p["keys"] = prop("array", "1-16 个按键或组合键");
        p["mode"] = input_mode();
        p["hold_ms"] = prop("integer", "单键按住毫秒数（0-5000）");
        p["gap_ms"] = prop("integer", "多键间隔毫秒数（0-5000）");
        p["after_ms"] = prop("integer", "等待新画面上限（毫秒）");
        p["expected_seq"] = prop("integer", "期望匹配的画面序号");
        p["intent"] = prop("string", "向用户展示的简短操作目的");
        Value req = Value::array();
        req.as_array().push_back("keys");
        a.push_back(make_schema("ex_c_use_keys", "在一次校验调用中发送按键、组合键或短按住。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["text"] = prop("string", "任务内容");
        p["mode"] = prop("string", "省略时沿用用户选择。仅已启用自动切换时可选 auto、background 或 drive，模拟可用 dry-run。");
        p["provider"] = prop("string", "模型提供方");
        p["decider"] = prop("string", "判定模型");
        Value req = Value::array();
        req.as_array().push_back("text");
        a.push_back(make_schema("ex_c_use_run_task", "在 Ex C-use 内选中内置模型时委托执行任务。", std::move(p), std::move(req)));
    }
    {
        Value p = Value::object();
        p["id"] = prop("integer", "任务 ID");
        Value req = Value::array();
        req.as_array().push_back("id");
        a.push_back(make_schema("ex_c_use_task_status", "按任务 ID 查询单个任务状态。", std::move(p), std::move(req)));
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
        if (hold_ms < 0 || hold_ms > 5000 || gap_ms < 0 || gap_ms > 5000) {
            is_error = true;
            return make_error_result("hold_ms 与 gap_ms 须在 0 到 5000 毫秒之间");
        }
        Value payload = args;
        Value lines = Value::array();
        if (hold_ms > 0) {
            if (keys->as_array().size() != 1) {
                is_error = true;
                return make_error_result("A timed hold needs exactly one key");
            }
            std::string k = keys->as_array()[0].as_string_or("");
            lines.as_array().push_back("hold " + k);
            lines.as_array().push_back("wait " + std::to_string(hold_ms));
            lines.as_array().push_back("release " + k);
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
        info["version"] = "1.3.19-cpp20";
        result["serverInfo"] = std::move(info);
        result["instructions"] =
#ifdef _WIN32
            "Ex C-use（ECU）仅可操作用户授权的 Windows 单个窗口。操作前请先调用 ex_c_use_observe 或 ex_c_use_windows 查看画面，"
            "后台操作仅限受支持的 UIA 控件，遇到权限或隐私阻止应立即停止。"
#else
            "Ex C-use（ECU）用于安全操作用户共享的 macOS 窗口。操作前请先调用 ex_c_use_observe 或 ex_c_use_windows 查看画面，"
#endif
            "优先使用 ex_c_use_step 在一次调用中执行校验并核对新画面。"
            "仅当返回 automatic_input=true 且 can_drive=true 时，由你逐步选择 mode。优先 background，"
            "系统快捷键、必须真实焦点或游戏输入时才用 drive，用完回后台。单应用共享时两种模式都受共享范围限制。"
            "先用原模式松开按键和鼠标。不确定操作是否生效时先核对，勿换模式重发。"
            "结束时调用 ex_c_use_stop(completed=true) 交还控制。";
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
                    std::lock_guard<std::mutex> lock(out_mu);
                    out << ecu::json::dump(*resp) << "\n" << std::flush;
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
