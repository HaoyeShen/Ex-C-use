#pragma once

#include "ecu_json.hpp"

#include <optional>
#include <string>
#include <vector>

namespace ecu::notes {

/// Per-app notes store (~/.ex-c-use/app-notes.json).
class AppNotesStore {
public:
    explicit AppNotesStore(std::string path = "");

    static std::string default_path();
    static std::string app_key(std::string_view name);

    ecu::json::Value list_json() const;
    ecu::json::Value add(std::string_view app, std::string_view line);
    ecu::json::Value remove(std::string_view app);
    std::vector<std::string> notes_for(std::string_view app) const;

    static constexpr size_t kMaxApps = 10;
    static constexpr size_t kMaxLines = 5;
    static constexpr size_t kMaxChars = 200;
    static constexpr size_t kMaxAppName = 256;

private:
    std::optional<ecu::json::Value> load_map() const;
    bool save_map(const ecu::json::Value& map, std::string* err_out) const;
    std::string path_;
};

/// Handles `ecu-hub notes --json list|add|remove ...` CLI invocations.
int run_cli(int argc, char** argv);

}  // namespace ecu::notes
