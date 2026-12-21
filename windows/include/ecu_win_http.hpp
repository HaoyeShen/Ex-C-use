#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <string>

namespace ecu::win {
using Headers = std::map<std::string, std::string>;
bool allowed_url(const std::string& url, bool audio_only);
void live_loop(const std::string& url, const Headers& headers, const std::string& setup,
               const std::atomic_bool& cancelled, const std::function<void()>& ready,
               const std::function<std::string()>& next, const std::function<void(const std::string&)>& received);
}  // namespace ecu::win
