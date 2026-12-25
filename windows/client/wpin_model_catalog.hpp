#pragma once

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

namespace wpin::client {

enum class ModelCatalogStatus {
    Success, Unsupported, MissingKey, UnsafeAddress, Unauthorized, RateLimited, Unavailable,
    InvalidResponse, Cancelled
};

struct ModelCatalogResult {
    std::vector<std::string> models;
    std::string endpoint; // Safe for UI; excludes query parameters and custom paths.
    ModelCatalogStatus status = ModelCatalogStatus::Unsupported;
};

ModelCatalogResult query_model_catalog(std::string_view provider, const std::atomic_bool* cancelled = nullptr);
std::string model_catalog_destination(std::string_view provider);

}  // namespace wpin::client
