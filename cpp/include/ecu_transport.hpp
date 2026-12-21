#pragma once

#include <cstdint>

namespace ecu {
// Unix 文件描述符为 int。Win64 的 SOCKET 和命名管道 HANDLE 均为指针宽度。
#ifdef _WIN32
using Socket = std::uintptr_t;
using Control = std::intptr_t;
#else
using Socket = int;
using Control = int;
#endif
inline constexpr Socket invalid_socket = static_cast<Socket>(-1);
}  // namespace ecu
