#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace ecu::cli {

/// Native C++20 `update` CLI subcommand (`check` / `download --json`).
int run_update(int argc, char** argv);

/// Native C++20 `speech-model` CLI subcommand (also transcribes PCM on stdin).
int run_speech_model(int argc, char** argv);

bool is_local_model(std::string_view spec);
std::string alternate_local_model(std::string_view exclude);
std::filesystem::path model_folder(std::string_view spec, bool verify_hashes);

}  // namespace ecu::cli
