#pragma once

#include "ecu_transport.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ecu::win {

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit Handle(HANDLE v = INVALID_HANDLE_VALUE) : h(v) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h(other.release()) {}
    ~Handle() { if (*this) CloseHandle(h); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
    HANDLE release() { auto old = h; h = INVALID_HANDLE_VALUE; return old; }
};

std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);
std::filesystem::path app_dir();
std::filesystem::path executable_dir();
std::string environment(const char* name);
// Explicit UI operations on the current user's allowlisted provider keys.
bool has_credential(std::string_view key);
bool store_credential(std::string_view key, std::string_view value);
bool remove_credential(std::string_view key);
std::string sha256_file(const std::filesystem::path& path, uint64_t* length);
std::string normalize_words(std::string_view text, bool fold);
bool valid_note(std::string_view text);
bool current_user_only(HANDLE file);
bool create_private_file(const std::filesystem::path& name, std::string_view bytes);
bool atomic_write(const std::filesystem::path& name, std::string_view bytes);
std::optional<std::string> read_private(const std::filesystem::path& name, DWORD max,
                                        bool empty_if_missing = false);
struct WriterLock {
    Handle file;
    explicit WriterLock(const std::filesystem::path& name);
    bool lock() const;
};

struct PrivateSecurity {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
    PrivateSecurity();
    ~PrivateSecurity();
    PrivateSecurity(const PrivateSecurity&) = delete;
    PrivateSecurity& operator=(const PrivateSecurity&) = delete;
};

std::string pipe_name(int port);
std::string marker_value(int port);
std::string resolve_pipe();
Control new_pipe(const std::string& path, bool first);
Control connect_pipe(const std::string& path);
bool accept_pipe(Control fd, HANDLE stop);
bool write_pipe(Control fd, std::string_view bytes, HANDLE stop = nullptr);
bool read_line(Control fd, std::string& carry, std::string& line, int timeout_ms = 15000,
               HANDLE stop = nullptr);
void wait_pipe_reader(Control fd, HANDLE stop);
void close_pipe(Control fd);
struct ClientPresence {
    Handle file;
    void mark(const std::string& id);
};
bool winsock();
std::string run_cli(const std::string& vendor, const std::string& prompt,
                    const std::function<bool(const std::string&)>& on_line,
                    const std::atomic_bool& cancelled, std::string* full);
}  // namespace ecu::win
