#include "ecu_win.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>

namespace ecu::win {
namespace {

struct Winsock {
    WSADATA data{};
    bool initialized = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    ~Winsock() { if (initialized) WSACleanup(); }
};

HANDLE handle(Control value) { return reinterpret_cast<HANDLE>(value); }

// stop 与 I/O 一起等待。取消后等待内核归还 OVERLAPPED 及缓冲区，禁止提前释放。
struct Operation {
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    OVERLAPPED state{};
    Operation() { state.hEvent = event.h; }
    bool complete(HANDLE pipe, DWORD timeout, HANDLE stop, DWORD& bytes) {
        HANDLE events[] = {event.h, stop};
        DWORD result = WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout);
        if (result == WAIT_OBJECT_0 && (!stop || WaitForSingleObject(stop, 0) == WAIT_TIMEOUT))
            return GetOverlappedResult(pipe, &state, &bytes, FALSE) != FALSE;
        CancelIoEx(pipe, &state);
        GetOverlappedResult(pipe, &state, &bytes, TRUE);
        return false;
    }
};

uint64_t created(HANDLE process) {
    FILETIME birth{}, exit{}, kernel{}, app{};
    if (!GetProcessTimes(process, &birth, &exit, &kernel, &app)) return 0;
    return (static_cast<uint64_t>(birth.dwHighDateTime) << 32) | birth.dwLowDateTime;
}

struct Endpoint { int port = 0; DWORD pid = 0; uint64_t birth = 0; };

std::optional<Endpoint> endpoint() {
    const auto raw = read_private(app_dir() / L"app-endpoint", 96);
    if (!raw) return {};
    std::istringstream input(*raw);
    Endpoint entry;
    char extra;
    if (!(input >> entry.port >> entry.pid >> entry.birth) || input >> extra ||
        !entry.birth || !entry.pid || pipe_name(entry.port).empty()) return {};
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.pid));
    if (!process || WaitForSingleObject(process.h, 0) != WAIT_TIMEOUT ||
        created(process.h) != entry.birth) return {};
    return entry;
}

bool port_override(int& port) {
    auto configured = environment("EX_C_USE_PORT");
    if (configured.empty()) return false;
    const auto* end = configured.data() + configured.size();
    auto value = std::from_chars(configured.data(), end, port);
    if (value.ec != std::errc{} || value.ptr != end || port < 1 || port > 65535) port = 0;
    return true;
}

bool local_name(const std::string& path) {
    const auto dash = path.find_last_of('-');
    if (dash == path.npos) return false;
    int port = 0;
    auto value = std::from_chars(path.data() + dash + 1, path.data() + path.size(), port);
    return value.ec == std::errc{} && path == pipe_name(port);
}

}  // namespace

bool winsock() { static const Winsock instance; return instance.initialized; }

std::string marker_value(int port) {
    const auto time = created(GetCurrentProcess());
    if (!time || pipe_name(port).empty()) return {};
    return std::to_string(port) + " " + std::to_string(GetCurrentProcessId()) + " " + std::to_string(time);
}

std::string resolve_pipe() {
    try {
        int port = 0;
        if (port_override(port)) return pipe_name(port);
        auto active = endpoint();
        return active ? pipe_name(active->port) : std::string{};
    } catch (...) { return {}; }
}

Control new_pipe(const std::string& path, bool first) {
    if (!local_name(path)) return -1;
    PrivateSecurity security;
    const auto access = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                        (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    HANDLE server = CreateNamedPipeW(wide(path).c_str(), access,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        PIPE_UNLIMITED_INSTANCES, 65536, 65536, 1000, &security.sa);
    return reinterpret_cast<Control>(server);
}

Control connect_pipe(const std::string& path) try {
    if (!local_name(path)) return -1;
    const auto name = wide(path);
    int forced = 0;
    const bool use_override = port_override(forced);
    auto active = endpoint();
    if (use_override ? pipe_name(forced) != path : (!active || path != pipe_name(active->port))) return -1;
    const auto deadline = GetTickCount64() + 1500;
    do {
        Handle pipe(CreateFileW(name.c_str(), FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE,
            0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (pipe) {
            ULONG pid = 0;
            if (!GetNamedPipeServerProcessId(pipe.h, &pid) || !current_user_only(pipe.h)) return -1;
            if (active && path == pipe_name(active->port) && pid != active->pid) return -1;
            return reinterpret_cast<Control>(pipe.release());
        }
        if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeW(name.c_str(), 300)) return -1;
    } while (GetTickCount64() < deadline);
    return -1;
} catch (...) { return -1; }

bool accept_pipe(Control fd, HANDLE stop) {
    Operation io;
    if (!io.event || WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return false;
    if (ConnectNamedPipe(handle(fd), &io.state)) return true;
    const auto error = GetLastError();
    DWORD count = 0;
    return error == ERROR_PIPE_CONNECTED ||
           (error == ERROR_IO_PENDING && io.complete(handle(fd), INFINITE, stop, count));
}

bool write_pipe(Control fd, std::string_view bytes, HANDLE stop) {
    while (!bytes.empty()) {
        Operation io;
        if (!io.event || (stop && WaitForSingleObject(stop, 0) != WAIT_TIMEOUT)) return false;
        DWORD count = 0;
        auto n = static_cast<DWORD>(std::min<size_t>(65536, bytes.size()));
        if (!WriteFile(handle(fd), bytes.data(), n, &count, &io.state)) {
            if (GetLastError() != ERROR_IO_PENDING || !io.complete(handle(fd), 15000, stop, count)) return false;
        }
        if (!count || count > n) return false;
        bytes.remove_prefix(count);
    }
    return true;
}

bool read_line(Control fd, std::string& carry, std::string& line, int timeout_ms, HANDLE stop) {
    const auto start = GetTickCount64();
    for (;;) {
        if (stop && WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return false;
        const size_t end = carry.find('\n');
        if (end != carry.npos) {
            line.assign(carry, 0, end);
            carry.erase(0, end + 1);
            return true;
        }
        const auto elapsed = GetTickCount64() - start;
        if (timeout_ms >= 0 && elapsed >= static_cast<DWORD>(timeout_ms)) return false;
        const auto wait = timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms) - static_cast<DWORD>(elapsed);
        Operation io;
        if (!io.event) return false;
        DWORD count = 0;
        char data[16384];
        if (!ReadFile(handle(fd), data, sizeof(data), &count, &io.state)) {
            if (GetLastError() != ERROR_IO_PENDING || !io.complete(handle(fd), wait, stop, count)) return false;
        }
        if (!count || carry.size() + count > (stop ? 16u : 32u) * 1024 * 1024) return false;
        carry.append(data, count);
    }
}

void wait_pipe_reader(Control fd, HANDLE stop) {
    // 单次调用由客户端读完响应后关闭。避免无期限 FlushFileBuffers 阻塞急停和退出。
    Operation io;
    if (!io.event || WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return;
    DWORD count = 0;
    char unused = 0;
    if (!ReadFile(handle(fd), &unused, 1, &count, &io.state) && GetLastError() == ERROR_IO_PENDING)
        io.complete(handle(fd), 1500, stop, count);
}

void close_pipe(Control fd) {
    if (fd != -1) CloseHandle(handle(fd));
}

void ClientPresence::mark(const std::string& id) try {
    if (file || id.empty() || id.size() > 40 ||
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != id.npos) return;
    auto name = app_dir() / (L"client-" + wide(id) + L"." + std::to_wstring(GetCurrentProcessId()) + L".ready");
    PrivateSecurity security;
    file.h = CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                          &security.sa, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
} catch (...) {
    // 在线状态不授予权限，标记失败不能改变会话门控。
}
}  // namespace ecu::win
