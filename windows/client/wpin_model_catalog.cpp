#include "wpin_model_catalog.hpp"

#include "ecu_planner.hpp"
#include "ecu_win_http.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <optional>
#include <set>

namespace wpin::client {
namespace {

using Status = ModelCatalogStatus;
using Clock = std::chrono::steady_clock;
constexpr size_t byte_limit = 8 * 1024 * 1024;
constexpr size_t model_limit = 5000;
constexpr size_t model_id_limit = 128; // Native model editor limit.
constexpr unsigned page_limit = 20;

enum class Protocol { openai_style, anthropic, gemini, ollama };

struct Route {
    std::string_view vendor;
    Protocol protocol;
    std::string_view default_base;
    std::string_view default_endpoint;
};

constexpr std::array routes{
    Route{"openai", Protocol::openai_style, "https://api.openai.com/v1", "https://api.openai.com/v1/models"},
    Route{"anthropic", Protocol::anthropic, "https://api.anthropic.com/v1", "https://api.anthropic.com/v1/models"},
    Route{"gemini", Protocol::gemini, "https://generativelanguage.googleapis.com/v1beta",
          "https://generativelanguage.googleapis.com/v1beta/models"},
    Route{"deepseek", Protocol::openai_style, "https://api.deepseek.com/v1", "https://api.deepseek.com/models"},
    Route{"openrouter", Protocol::openai_style, "https://openrouter.ai/api/v1", "https://openrouter.ai/api/v1/models/user"},
    Route{"ollama", Protocol::ollama, "http://127.0.0.1:11434/v1", "http://127.0.0.1:11434/api/tags"},
};

const Route* find_route(std::string_view provider) {
    const auto vendor = provider.substr(0, provider.find(':'));
    const auto it = std::ranges::find(routes, vendor, &Route::vendor);
    return it == routes.end() ? nullptr : &*it;
}

bool alphanumeric(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool model_id(std::string_view id) {
    constexpr auto allowed = "-._/:+@";
    return !id.empty() && id.size() <= model_id_limit && alphanumeric(id.front()) &&
           id.find("..") == id.npos && id.find("//") == id.npos &&
           std::ranges::all_of(id, [&](char c) {
               return alphanumeric(c) || std::string_view(allowed).find(c) != std::string_view::npos;
           });
}

bool printable(std::string_view value) {
    return std::ranges::all_of(value, [](char c) { return c >= 33 && c <= 126; });
}

bool echoes_key(std::string_view value, std::string_view key) {
    return !key.empty() && (value == key || (key.size() >= 6 && value.find(key) != value.npos));
}

bool key_like(std::string_view value) {
    if (value.size() < 20) return false;
    return value.starts_with("sk-") || value.starts_with("sk_") || value.starts_with("AIza");
}

bool safe_labels(std::string_view host) {
    if (host.empty() || host.size() > 253 || host.back() == '.') return false;
    while (!host.empty()) {
        const auto label = host.substr(0, host.find('.'));
        if (label.empty() || label.size() > 63 || !alphanumeric(label.front()) ||
            !alphanumeric(label.back()) ||
            !std::ranges::all_of(label, [](char c) { return alphanumeric(c) || c == '-'; })) return false;
        host.remove_prefix(std::min(label.size() + 1, host.size()));
    }
    return true;
}

bool safe_path(std::string_view path, std::string_view key) {
    while (!path.empty()) {
        path.remove_prefix(1);
        auto part = path.substr(0, path.find('/'));
        if (part.empty() || part == "." || part == ".." || echoes_key(part, key) || key_like(part) ||
            !std::ranges::all_of(part, [](char c) { return alphanumeric(c) || c == '-' || c == '_' || c == '.'; }))
            return false;
        path.remove_prefix(part.size());
    }
    return true;
}

std::string_view checked_origin(std::string_view base, bool local, std::string_view key) {
    if (base.size() > 2048 || base.find_first_of("?#%@\\") != base.npos || !printable(base) ||
        echoes_key(base, key)) return {};
    const auto scheme = base.starts_with("https://") ? 8U : local && base.starts_with("http://") ? 7U : 0U;
    if (!scheme) return {};
    const auto boundary = base.find('/', scheme);
    const auto origin = base.substr(0, boundary);
    auto authority = origin.substr(scheme);
    auto host = authority.substr(0, authority.find(':'));
    if (authority.starts_with('[')) {
        const auto close = authority.find(']');
        if (close == authority.npos) return {};
        host = authority.substr(0, close + 1);
        const auto address = host.substr(1, host.size() - 2);
        if (address.empty() || address.find(':') == address.npos ||
            address.find_first_not_of("0123456789ABCDEFabcdef:.") != address.npos) return {};
    } else if (!safe_labels(host)) return {};
    if (local && host != "127.0.0.1" && host != "[::1]") return {};
    if (key_like(host)) return {};
    authority.remove_prefix(host.size());
    if (!authority.empty()) {
        if (!authority.starts_with(':')) return {};
        const auto port = authority.substr(1);
        unsigned number = 0;
        const auto parsed = std::from_chars(port.data(), port.data() + port.size(), number);
        if (parsed.ec != std::errc{} || parsed.ptr != port.data() + port.size() || !number ||
            number > 65535 || port != std::to_string(number)) return {};
    }
    if (boundary != base.npos && !safe_path(base.substr(boundary), key)) return {};
    return origin;
}

struct Destination {
    std::string url;
    std::string display;
};

std::optional<Destination> address_for(const Route& route, const ecu::planner::ProviderSpec& provider) {
    const bool local = route.protocol == Protocol::ollama;
    const auto origin = checked_origin(provider.base_url, local, provider.api_key);
    if (origin.empty()) return std::nullopt;
    const bool official = provider.base_url == route.default_base;
    Destination endpoint{};
    if (official) {
        endpoint.url = route.default_endpoint;
        endpoint.display = endpoint.url;
    } else {
        endpoint.url = provider.base_url;
        if (local && endpoint.url.ends_with("/v1")) endpoint.url.resize(endpoint.url.size() - 3);
        endpoint.url += local ? "/api/tags" : "/models";
        endpoint.display = origin;
    }
    if (!ecu::win::allowed_url(endpoint.url, local)) return std::nullopt;
    return endpoint;
}

std::string query_escape(std::string_view value) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (unsigned char c : value) {
        if (alphanumeric(static_cast<char>(c)) || c == '-' || c == '_' || c == '.' || c == '~') {
            encoded.push_back(static_cast<char>(c));
        } else {
            encoded.push_back('%');
            encoded.push_back(hex[c >> 4]);
            encoded.push_back(hex[c & 15]);
        }
    }
    return encoded;
}

std::string request_url(const Destination& endpoint, Protocol protocol, std::string_view cursor) {
    auto url = endpoint.url;
    if (protocol == Protocol::gemini) {
        url += "?pageSize=200";
        if (!cursor.empty()) url += "&pageToken=" + query_escape(cursor);
    } else if (protocol == Protocol::anthropic) {
        url += "?limit=100";
        if (!cursor.empty()) url += "&after_id=" + query_escape(cursor);
    }
    return url;
}

std::string_view string_field(const ecu::json::Value& object, std::string_view field) {
    const auto* value = object.get(field);
    return value && value->is_string() ? value->as_string() : std::string_view{};
}

bool catalogue_page(std::string_view body, Protocol protocol, std::string_view key,
                    std::set<std::string>& models, std::string& cursor) {
    const auto root = ecu::json::parse(body);
    if (!root || !root->is_object()) return false;
    const bool gemini = protocol == Protocol::gemini, ollama = protocol == Protocol::ollama;
    const auto* rows = root->get(gemini || ollama ? "models" : "data");
    if (!rows || !rows->is_array() || rows->as_array().size() > model_limit) return false;
    size_t validated = 0;
    for (const auto& row : rows->as_array()) {
        auto id = string_field(row, gemini || ollama ? "name" : "id");
        if (ollama && id.empty()) id = string_field(row, "model");
        if (echoes_key(id, key)) return false;
        if (gemini && id.starts_with("models/")) {
            id.remove_prefix(7);
            if (echoes_key(id, key)) return false;
        }
        if (!model_id(id) || key_like(id) || (gemini && id.find_first_of("/:@+") != id.npos)) continue;
        ++validated;
        if (gemini) {
            const auto* methods = row.get("supportedGenerationMethods");
            if (methods && (!methods->is_array() || !std::ranges::any_of(methods->as_array(), [](const auto& value) {
                    return value.is_string() && value.as_string() == "generateContent";
                }))) continue;
        }
        models.emplace(id);
        if (models.size() > model_limit) return false;
    }
    if (!validated && !rows->as_array().empty()) return false;

    cursor.clear();
    if (gemini) {
        if (const auto* token = root->get("nextPageToken"); token && !token->is_null()) {
            if (!token->is_string()) return false;
            cursor = token->as_string();
        }
    } else if (protocol == Protocol::anthropic) {
        if (const auto* more = root->get("has_more")) {
            if (!more->is_bool()) return false;
            if (more->as_bool()) {
                cursor = string_field(*root, "last_id");
                if (!model_id(cursor)) return false;
            }
        }
    }
    return cursor.size() <= 2048 && printable(cursor) && !echoes_key(cursor, key) && !key_like(cursor);
}

Status status_for(long status) {
    if (status >= 200 && status < 300) return Status::Success;
    if (status == 401 || status == 403) return Status::Unauthorized;
    if (status == 429) return Status::RateLimited;
    if (status >= 300 && status < 400) return Status::UnsafeAddress;
    return Status::Unavailable;
}

}  // namespace

std::string model_catalog_destination(std::string_view provider) try {
    const auto* route = find_route(provider);
    if (!route) return {};
    const auto destination = address_for(*route, ecu::planner::resolve_provider(std::string(route->vendor)));
    return destination ? destination->display : std::string{};
} catch (...) { return {}; }

ModelCatalogResult query_model_catalog(std::string_view provider, const std::atomic_bool* cancelled) {
    ModelCatalogResult result;
    const auto stopped = [&] { return cancelled && cancelled->load(); };
    const auto fail = [&](Status status) {
        result.status = status;
        result.models.clear();
        return std::move(result);
    };
    try {
        if (stopped()) return fail(Status::Cancelled);
        const auto* route = find_route(provider);
        if (!route) return fail(Status::Unsupported);
        const auto config = ecu::planner::resolve_provider(std::string(route->vendor));
        const auto endpoint = address_for(*route, config);
        if (!endpoint) return fail(Status::UnsafeAddress);
        result.endpoint = endpoint->display;
        const auto& key = config.api_key;
        if (route->protocol != Protocol::ollama && (key.empty() || key.size() > 4096 || !printable(key)))
            return fail(Status::MissingKey);
        ecu::win::Headers headers{{"Accept", "application/json"}};
        switch (route->protocol) {
            case Protocol::gemini: headers["x-goog-api-key"] = key; break;
            case Protocol::anthropic:
                headers["x-api-key"] = key;
                headers["anthropic-version"] = "2023-06-01";
                break;
            case Protocol::openai_style: headers["Authorization"] = "Bearer " + key; break;
            case Protocol::ollama: break;
        }

        const auto deadline = Clock::now() + std::chrono::seconds(20);
        size_t remaining = byte_limit;
        std::set<std::string> models, cursors;
        std::string cursor;
        for (unsigned page = 0; page < page_limit; ++page) {
            if (stopped()) return fail(Status::Cancelled);
            const auto time_left = std::chrono::duration<double>(deadline - Clock::now()).count();
            if (time_left <= 0) return fail(Status::Unavailable);
            const auto reply = ecu::win::get_bounded(request_url(*endpoint, route->protocol, cursor), headers,
                                                     std::min(10., time_left), remaining, cancelled);
            if (stopped()) return fail(Status::Cancelled);
            const auto status = status_for(reply.status);
            if (status != Status::Success) return fail(status);
            if (reply.limit_exceeded || reply.body.size() > remaining ||
                !catalogue_page(reply.body, route->protocol, key, models, cursor))
                return fail(Status::InvalidResponse);
            if (stopped()) return fail(Status::Cancelled);
            if (Clock::now() >= deadline) return fail(Status::Unavailable);
            remaining -= reply.body.size();
            if (cursor.empty()) {
                result.status = Status::Success;
                result.models.assign(models.begin(), models.end());
                return result;
            }
            if (!remaining || !cursors.insert(cursor).second) return fail(Status::InvalidResponse);
        }
        return fail(Status::InvalidResponse);
    } catch (...) {
        return fail(stopped() ? Status::Cancelled : Status::Unavailable);
    }
}

}  // namespace wpin::client
