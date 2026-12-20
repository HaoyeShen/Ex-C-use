#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ecu::connect {

struct Snapshot {
    std::string data;
    unsigned mode = 0600;
    bool operator==(const Snapshot&) const = default;
};

using File = std::optional<Snapshot>;
struct Change {
    std::filesystem::path relative;
    File before;
    File after;
};

File read_profile(const std::filesystem::path& home, const std::filesystem::path& relative);
void commit(const std::filesystem::path& home, const std::vector<Change>& changes);

}  // namespace ecu::connect
