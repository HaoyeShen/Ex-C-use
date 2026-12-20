#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace ecu::crypto {

/// Computes SHA-1 digest (20 bytes) and returns raw bytes as std::string (for RFC 6455 handshake).
std::string sha1_raw(std::string_view input);

/// Computes HMAC-SHA256 hex digest (lowercase 64 chars) for owner token verification.
std::string hmac_sha256_hex(std::string_view key, std::string_view message);

/// Constant-time string comparison.
bool constant_time_equal(std::string_view a, std::string_view b);

/// Computes RFC 6455 Sec-WebSocket-Accept header value from Sec-WebSocket-Key.
std::string ws_accept_key(std::string_view client_key);

/// Generates a random lowercase hex token of `num_bytes * 2` characters.
std::string random_hex(size_t num_bytes);

}  // namespace ecu::crypto
