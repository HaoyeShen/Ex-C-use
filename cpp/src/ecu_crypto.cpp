#include "ecu_crypto.hpp"
#include "ecu_fast.hpp"

#ifndef _WIN32
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <Security/SecRandom.h>
#endif
#include <vector>

namespace ecu::crypto {

#ifndef _WIN32
std::string sha1_raw(std::string_view input) {
    unsigned char digest[CC_SHA1_DIGEST_LENGTH];
    CC_SHA1(input.data(), static_cast<CC_LONG>(input.size()), digest);
    return std::string(reinterpret_cast<const char*>(digest), CC_SHA1_DIGEST_LENGTH);
}

std::string hmac_sha256_hex(std::string_view key, std::string_view message) {
    unsigned char mac[CC_SHA256_DIGEST_LENGTH];
    CCHmac(kCCHmacAlgSHA256,
           key.data(), key.size(),
           message.data(), message.size(),
           mac);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(CC_SHA256_DIGEST_LENGTH * 2);
    for (unsigned char b : mac) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}
#endif
bool constant_time_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

std::string ws_accept_key(std::string_view client_key) {
    static constexpr std::string_view kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string combined;
    combined.reserve(client_key.size() + kGuid.size());
    combined.append(client_key);
    combined.append(kGuid);
    const std::string raw = sha1_raw(combined);
    return ecu::fast::base64_encode(reinterpret_cast<const uint8_t*>(raw.data()), raw.size());
}

#ifndef _WIN32
std::string random_hex(size_t num_bytes) {
    std::vector<uint8_t> buf(num_bytes, 0);
    if (num_bytes > 0) {
        (void)SecRandomCopyBytes(kSecRandomDefault, num_bytes, buf.data());
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(num_bytes * 2);
    for (uint8_t b : buf) {
        out.push_back(kHex[(b >> 4) & 0x0F]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}
#endif
}  // namespace ecu::crypto
