#include "ecu_win.hpp"
#include "ecu_crypto.hpp"

#include <bcrypt.h>
#include <array>
#include <fstream>
#include <stdexcept>

namespace ecu {
namespace {
void check(NTSTATUS result) {
    if (result < 0) throw std::runtime_error("Windows 加密服务调用失败。");
}

struct Algorithm {
    BCRYPT_ALG_HANDLE handle = nullptr;
    Algorithm(LPCWSTR name, bool hmac) {
        check(BCryptOpenAlgorithmProvider(&handle, name, nullptr, hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0));
    }
    ~Algorithm() { BCryptCloseAlgorithmProvider(handle, 0); }
    Algorithm(const Algorithm&) = delete;
    Algorithm& operator=(const Algorithm&) = delete;
};

class Digest {
    Algorithm algorithm_;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
public:
    explicit Digest(LPCWSTR name, std::optional<std::string_view> key = std::nullopt)
        : algorithm_(name, key.has_value()) {
        if (key && key->size() > MAXDWORD) throw std::length_error("密钥过长。");
        check(BCryptCreateHash(algorithm_.handle, &hash_, nullptr, 0,
            key ? reinterpret_cast<PUCHAR>(const_cast<char*>(key->data())) : nullptr,
            key ? static_cast<ULONG>(key->size()) : 0, 0));
    }
    ~Digest() { if (hash_) BCryptDestroyHash(hash_); }
    void update(std::string_view bytes) {
        if (bytes.size() > MAXDWORD) throw std::length_error("摘要输入过长。");
        if (!bytes.empty()) check(BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                                                static_cast<ULONG>(bytes.size()), 0));
    }
    std::string finish(ULONG size) {
        std::string result(size, '\0');
        check(BCryptFinishHash(hash_, reinterpret_cast<PUCHAR>(result.data()), size, 0));
        return result;
    }
};

std::string hex(std::string_view data) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(data.size() * 2);
    for (unsigned char byte : data) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15]);
    }
    return result;
}
}  // namespace

namespace crypto {
std::string sha1_raw(std::string_view input) {
    Digest hash(BCRYPT_SHA1_ALGORITHM); // 仅用于 RFC 6455 升级握手。
    hash.update(input);
    return hash.finish(20);
}

std::string hmac_sha256_hex(std::string_view key, std::string_view message) {
    Digest hash(BCRYPT_SHA256_ALGORITHM, key);
    hash.update(message);
    return hex(hash.finish(32));
}

std::string random_hex(size_t count) {
    if (count > MAXDWORD) throw std::length_error("随机数请求过长。");
    std::string data(count, '\0');
    if (count) check(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(data.data()),
                                     static_cast<ULONG>(count), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
    return hex(data);
}
}  // namespace crypto

namespace win {
std::string sha256_file(const std::filesystem::path& path, uint64_t* length) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    Digest digest(BCRYPT_SHA256_ALGORITHM);
    std::array<char, 65536> buffer{};
    uint64_t size = 0;
    while (file.good()) {
        file.read(buffer.data(), buffer.size());
        const auto n = static_cast<size_t>(file.gcount());
        digest.update({buffer.data(), n});
        size += n;
    }
    if (file.bad() || !file.eof()) return {};
    if (length) *length = size;
    return hex(digest.finish(32));
}
}  // namespace win
}  // namespace ecu
