#pragma once
#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <string>

namespace ecu::win {
using Headers = std::map<std::string, std::string>;
bool allowed_url(const std::string& url, bool audio_only);
struct BoundedGet {
    long status = 0;
    std::string body;
    bool limit_exceeded = false;
};
BoundedGet get_bounded(const std::string& url, const Headers& headers, double timeout,
                       size_t max_bytes, const std::atomic_bool* cancelled);
void live_loop(const std::string& url, const Headers& headers, const std::string& setup,
               const std::atomic_bool& cancelled, const std::function<void()>& ready,
               const std::function<std::string()>& next, const std::function<void(const std::string&)>& received);
}  // namespace ecu::win
