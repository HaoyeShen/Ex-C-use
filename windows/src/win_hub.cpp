#include "ecu_hub.hpp"
#include "ecu_win.hpp"

#include <algorithm>
#include <iostream>

namespace ecu::hub {

void Hub::launch(std::function<void()> job, Socket fd) {
    std::lock_guard lock(workers_mu_);
    if (!running_.load()) {
        if (fd != invalid_socket) closesocket(fd);
        return;
    }
    std::erase_if(workers_, [](auto& worker) {
        return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
    if (fd != invalid_socket) client_fds_.insert(fd);
    workers_.push_back(std::async(std::launch::async, [this, fd, work = std::move(job)] {
        try { work(); } catch (...) { std::cerr << "本地会话工作已中止。\n"; }
        if (fd != invalid_socket) {
            std::lock_guard guard(workers_mu_);
            client_fds_.erase(fd);
            closesocket(fd);
        }
    }));
}

void Hub::write_endpoint_marker() {
    const auto path = win::app_dir() / L"app-endpoint";
    const auto value = win::marker_value(bound_port_.load());
    if (value.empty() || !win::atomic_write(path, value))
        throw std::runtime_error("无法发布当前用户的控制端点。");
    marker_path_ = win::utf8(path.native());
    marker_value_ = value;
}

void Hub::remove_endpoint_marker() {
    if (marker_path_.empty()) return;
    // 在同一句柄上核对并删除，避免停止旧 Hub 时误删新进程的端点。
    win::Handle file(CreateFileW(win::wide(marker_path_).c_str(), GENERIC_READ | DELETE | READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    char bytes[97]{};
    DWORD count = 0;
    if (file && win::current_user_only(file.h) && ReadFile(file.h, bytes, sizeof(bytes), &count, nullptr) &&
        std::string_view(bytes, count) == marker_value_) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(file.h, FileDispositionInfo, &remove, sizeof(remove));
    }
    marker_path_.clear();
    marker_value_.clear();
}

bool Hub::start(std::string* error) {
    if (running_) return true;
    auto fail = [&](const char* reason) {
        if (error) *error = reason;
        if (running_) {
            stop();
        } else {
            if (ws_listen_fd_ != invalid_socket) closesocket(ws_listen_fd_);
            ws_listen_fd_ = invalid_socket;
            win::close_pipe(unix_listen_fd_);
            unix_listen_fd_ = -1;
            if (pipe_stop_) CloseHandle(pipe_stop_);
            pipe_stop_ = nullptr;
            remove_endpoint_marker();
            bound_port_ = 0;
        }
        return false;
    };
    if (cfg_.host != "127.0.0.1" || cfg_.port < 0 || cfg_.port > 65535)
        return fail("Windows Hub 仅允许绑定 IPv4 回环地址及有效端口。");
    if (!cfg_.socket_path.empty()) return fail("Windows 控制管道由当前用户身份和本地端口确定，禁止自定义。");
    if (cfg_.owner_token.size() < 32) return fail("缺少有效的本机会话所有者令牌。");
    if (!win::winsock()) return fail("无法初始化 Winsock。");

    try {
        ws_listen_fd_ = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                                    WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        if (ws_listen_fd_ == invalid_socket) return fail("无法创建本机 WebSocket。");
        const BOOL exclusive = TRUE;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(static_cast<u_short>(cfg_.port));
        int size = sizeof(address);
        u_long nonblocking = 1;
        if (setsockopt(ws_listen_fd_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                       reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0 ||
            bind(ws_listen_fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(ws_listen_fd_, 16) != 0 ||
            getsockname(ws_listen_fd_, reinterpret_cast<sockaddr*>(&address), &size) != 0 ||
            ioctlsocket(ws_listen_fd_, FIONBIO, &nonblocking) != 0)
            return fail("无法独占监听本机 WebSocket 端口。");
        bound_port_ = ntohs(address.sin_port);
        socket_path_ = win::pipe_name(bound_port_.load());
        pipe_stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        unix_listen_fd_ = win::new_pipe(socket_path_, true);
        if (!pipe_stop_ || unix_listen_fd_ == -1) return fail("无法独占创建用户专用控制管道。");
        write_endpoint_marker();
        running_ = true;
        ws_thread_ = std::thread([this] { ws_accept_loop(); });
        unix_thread_ = std::thread([this] { unix_accept_loop(); });
        if (!cfg_.ready_file.empty() && !win::create_private_file(win::wide(cfg_.ready_file), {}))
            return fail("无法独占创建启动通知文件。");
        std::cerr << "本机 ECU 已就绪 ws://127.0.0.1:" << bound_port_.load() << "/v1/session\n";
        return true;
    } catch (...) { return fail("无法安全地启动本机会话。"); }
}

void Hub::stop() {
    if (!running_.exchange(false)) return;
    SetEvent(pipe_stop_);
    if (ws_thread_.joinable()) ws_thread_.join();
    if (unix_thread_.joinable()) unix_thread_.join();
    closesocket(ws_listen_fd_);
    ws_listen_fd_ = invalid_socket;
    win::close_pipe(unix_listen_fd_);
    unix_listen_fd_ = -1;
    {
        std::lock_guard lock(mu_);
        if (active_session_) {
            active_session_->alive = false;
            active_session_->state_cv.notify_all();
        }
    }
    std::vector<std::future<void>> workers;
    {
        std::lock_guard lock(workers_mu_);
        for (Socket fd : client_fds_) shutdown(fd, SD_BOTH);
        workers.swap(workers_);
    }
    for (auto& worker : workers) worker.wait();
    CloseHandle(pipe_stop_);
    pipe_stop_ = nullptr;
    remove_endpoint_marker();
    bound_port_ = 0;
}

void Hub::ws_accept_loop() {
    while (running_) {
        WSAPOLLFD poll{ws_listen_fd_, POLLRDNORM, 0};
        int count = WSAPoll(&poll, 1, 100);
        if (!running_ || count < 0) break;
        if (!count) continue;
        Socket fd = accept(ws_listen_fd_, nullptr, nullptr);
        if (fd == invalid_socket) continue;
        u_long blocking = 0;
        DWORD timeout = 10000;
        BOOL yes = TRUE;
        if (ioctlsocket(fd, FIONBIO, &blocking) ||
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout)) ||
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes))) {
            closesocket(fd);
            continue;
        }
        launch([this, fd] { handle_ws_client(fd); }, fd);
    }
}

void Hub::unix_accept_loop() {
    // 接受一个客户端后先创建下一实例，避免名称空档及连续控制阻塞独立急停。
    while (running_) {
        const Control fd = unix_listen_fd_;
        const bool connected = win::accept_pipe(fd, pipe_stop_);
        if (!running_) break;
        Control next = -1;
        try { next = win::new_pipe(socket_path_, false); } catch (...) {}
        if (next == -1) {
            std::cerr << "无法继续接受用户控制请求，已暂停本机通道。\n";
            break;
        }
        unix_listen_fd_ = next;
        auto owner = std::make_shared<win::Handle>(reinterpret_cast<HANDLE>(fd));
        if (!connected) continue;
        launch([this, fd, owner = std::move(owner)]() mutable {
            auto lifetime = std::move(owner);
            handle_unix_client(fd);
        });
    }
}

}  // namespace ecu::hub
