#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace ecu::connect {
struct Patch {
    std::string text;
    bool registered;
};

Patch patch_config(std::string_view client, const std::filesystem::path& app, const std::string& text, bool remove);
int run(const std::filesystem::path& executable, int argc, char** argv);
}  // namespace ecu::connect
