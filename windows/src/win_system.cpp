#include "ecu_win.hpp"
#include "ecu_crypto.hpp"

#include <aclapi.h>
#include <sddl.h>
#include <wincred.h>
#include <algorithm>
#include <array>
#include <climits>
#include <memory>
#include <stdexcept>

namespace ecu::win {
namespace fs = std::filesystem;
namespace {

bool read_env(const wchar_t* name, std::wstring& value) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size || size > 32768) return false;
    value.resize(size, L'\0');
    const DWORD n = GetEnvironmentVariableW(name, value.data(), size);
    if (n == 0 || n >= size) return false;
    value.resize(n);
    return true;
}

std::wstring get_env(const wchar_t* name) {
    std::wstring value;
    if (!read_env(name, value)) return {};
    return value;
}

struct User {
    std::vector<BYTE> data;
    std::wstring sid;
    User() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            throw std::runtime_error("无法读取当前用户身份。");
        Handle owner(token);
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        data.resize(size);
        if (!size || !GetTokenInformation(token, TokenUser, data.data(), size, &size))
            throw std::runtime_error("无法校验用户身份。");
        LPWSTR text = nullptr;
        if (!ConvertSidToStringSidW(id(), &text)) throw std::runtime_error("无法校验用户标识。");
        sid = text;
        LocalFree(text);
    }
    PSID id() const { return reinterpret_cast<const TOKEN_USER*>(data.data())->User.Sid; }
};
const User& user() { static const User u; return u; }

bool safe_disk_file(HANDLE file, bool directory) {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
           !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
           ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory &&
           (directory || info.nNumberOfLinks == 1) && current_user_only(file);
}

bool api_key_name(std::string_view key) {
    constexpr std::string_view names[] = {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "GEMINI_API_KEY",
        "GOOGLE_API_KEY", "OPENROUTER_API_KEY", "AI_GATEWAY_API_KEY", "DEEPSEEK_API_KEY",
        "DASHSCOPE_API_KEY", "XAI_API_KEY", "GROQ_API_KEY"};
    return std::find(std::begin(names), std::end(names), key) != std::end(names);
}
bool credentials_enabled() {
    wchar_t value[2]{};
    return GetEnvironmentVariableW(L"EX_C_USE_USE_CREDENTIAL_MANAGER", value, 2) == 1 && value[0] == L'1';
}

std::wstring credential_target(std::string_view key) {
    return api_key_name(key) ? L"local.ex-c-use/" + wide(key) : std::wstring{};
}

struct WipeWideText {
    std::wstring& text;
    ~WipeWideText() { SecureZeroMemory(text.data(), text.size() * sizeof(wchar_t)); }
};

struct FreeCredential {
    void operator()(PCREDENTIALW item) const {
        if (item->CredentialBlob) SecureZeroMemory(item->CredentialBlob, item->CredentialBlobSize);
        CredFree(item);
    }
};

std::unique_ptr<CREDENTIALW, FreeCredential> read_credential(std::string_view key) {
    const auto target = credential_target(key);
    PCREDENTIALW item = nullptr;
    if (target.empty() || !CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &item)) return {};
    return std::unique_ptr<CREDENTIALW, FreeCredential>(item);
}

std::wstring_view credential_text(const CREDENTIALW& item) {
    const DWORD size = item.CredentialBlobSize;
    if (!item.CredentialBlob || !size || size > CRED_MAX_CREDENTIAL_BLOB_SIZE || size % sizeof(wchar_t)) return {};
    const std::wstring_view text(reinterpret_cast<const wchar_t*>(item.CredentialBlob), size / sizeof(wchar_t));
    if (text.find_first_of(L"\0\r\n", 0, 3) != text.npos ||
        !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                            nullptr, 0, nullptr, nullptr)) return {};
    return text;
}

}  // namespace

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw std::length_error("输入过长。");
    const int size = static_cast<int>(text.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    std::wstring out(n, L'\0');
    if (!n || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, out.data(), n) != n)
        throw std::invalid_argument("无效的 UTF-8 文本。");
    return out;
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    if (text.size() > INT_MAX) throw std::length_error("输入过长。");
    const int size = static_cast<int>(text.size());
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    if (!n || WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size,
                                  out.data(), n, nullptr, nullptr) != n)
        throw std::invalid_argument("无效的 UTF-16 文本。");
    return out;
}

std::string environment(const char* name) {
    const auto key = wide(name);
    std::wstring value;
    const WipeWideText wipe{value};
    if (read_env(key.c_str(), value)) return utf8(value);
    // 只允许用户明确启用后读取 ECU 自己的通用凭据，不枚举系统凭据。
    if (!credentials_enabled()) return {};
    const auto item = read_credential(name);
    return item ? utf8(credential_text(*item)) : std::string{};
}

bool has_credential(std::string_view key) {
    const auto item = read_credential(key);
    return item && !credential_text(*item).empty();
}

bool store_credential(std::string_view key, std::string_view value) {
    auto target = credential_target(key);
    if (target.empty() || value.empty() || value.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE * 2 ||
        value.find_first_of("\0\r\n", 0, 3) != value.npos) return false;
    const int count = static_cast<int>(value.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, nullptr, 0);
    if (length <= 0 || static_cast<size_t>(length) > CRED_MAX_CREDENTIAL_BLOB_SIZE / sizeof(wchar_t)) return false;
    std::wstring text(static_cast<size_t>(length), L'\0');
    const WipeWideText wipe{text};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, text.data(), length) != length)
        return false;
    CREDENTIALW item{};
    item.Type = CRED_TYPE_GENERIC;
    item.TargetName = target.data();
    item.Persist = CRED_PERSIST_LOCAL_MACHINE;
    item.CredentialBlob = reinterpret_cast<BYTE*>(text.data());
    item.CredentialBlobSize = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    return CredWriteW(&item, 0) != FALSE;
}

bool remove_credential(std::string_view key) {
    const auto target = credential_target(key);
    return !target.empty() && CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) != FALSE;
}

PrivateSecurity::PrivateSecurity() {
    const auto& sid = user().sid;
    const auto sddl = L"O:" + sid + L"D:P(A;OICI;FA;;;" + sid + L")";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                               &sa.lpSecurityDescriptor, nullptr))
        throw std::runtime_error("无法创建当前用户专用的访问控制列表。");
}
PrivateSecurity::~PrivateSecurity() { LocalFree(sa.lpSecurityDescriptor); }

bool current_user_only(HANDLE file) {
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR desc = nullptr;
    if (GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner, nullptr, &acl, nullptr, &desc) != ERROR_SUCCESS) return false;
    std::unique_ptr<void, decltype(&LocalFree)> release(desc, LocalFree);
    if (!owner || !EqualSid(owner, user().id()) || !acl || !IsValidAcl(acl) || !acl->AceCount) return false;
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(acl, i, &ace)) return false;
        const auto allow = static_cast<ACCESS_ALLOWED_ACE*>(ace);
        if (allow->Header.AceType != ACCESS_ALLOWED_ACE_TYPE ||
            !EqualSid(&allow->SidStart, user().id())) return false;
    }
    return true;
}

fs::path app_dir() {
    fs::path parent = get_env(L"APPDATA");
    if (!parent.is_absolute() || parent.native().starts_with(L"\\\\") ||
        GetDriveTypeW(parent.root_path().c_str()) != DRIVE_FIXED)
        throw std::runtime_error("请使用本机磁盘上的个人 APPDATA 目录。");
    const auto path = parent / L"Ex C-use";
    PrivateSecurity security;
    if (!CreateDirectoryW(path.c_str(), &security.sa) && GetLastError() != ERROR_ALREADY_EXISTS)
        throw std::runtime_error("无法创建 ECU 用户目录。");
    Handle directory(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!directory || !safe_disk_file(directory.h, true))
        throw std::runtime_error("ECU 用户目录归属或访问权限异常，已停止使用。");
    return path;
}

fs::path executable_dir() {
    std::wstring name(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!length || length >= name.size()) throw std::runtime_error("无法定位程序目录。");
    name.resize(length);
    return fs::path(name).parent_path();
}

std::string pipe_name(int port) {
    if (port < 1 || port > 65535) return {};
    return R"(\\.\pipe\Ex-C-use-)" + utf8(user().sid) + "-" + std::to_string(port);
}

bool create_private_file(const fs::path& path, std::string_view bytes) {
    if (bytes.size() > MAXDWORD) return false;
    PrivateSecurity security;
    Handle file(CreateFileW(path.c_str(), GENERIC_WRITE | READ_CONTROL | DELETE, 0, &security.sa,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) return false;
    DWORD written = 0;
    if (safe_disk_file(file.h, false) &&
        (bytes.empty() || (WriteFile(file.h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)
                           && written == bytes.size())) && FlushFileBuffers(file.h)) return true;
    FILE_DISPOSITION_INFO del{TRUE};
    SetFileInformationByHandle(file.h, FileDispositionInfo, &del, sizeof(del));
    return false;
}

bool atomic_write(const fs::path& path, std::string_view bytes) {
    const auto tmp = fs::path(path.native() + L".tmp." + wide(crypto::random_hex(12)));
    if (!create_private_file(tmp, bytes)) return false;
    if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

std::optional<std::string> read_private(const fs::path& path, DWORD max, bool empty_if_missing) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) {
        if (empty_if_missing && GetLastError() == ERROR_FILE_NOT_FOUND) return std::string{};
        return std::nullopt;
    }
    LARGE_INTEGER size{};
    if (!safe_disk_file(file.h, false) || !GetFileSizeEx(file.h, &size) ||
        size.QuadPart <= 0 || size.QuadPart > max) return std::nullopt;
    std::string result(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (!ReadFile(file.h, result.data(), static_cast<DWORD>(result.size()), &read, nullptr) ||
        read != result.size()) return std::nullopt;
    return result;
}

WriterLock::WriterLock(const fs::path& name) {
    PrivateSecurity security;
    file.h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &security.sa, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
}

bool WriterLock::lock() const {
    OVERLAPPED offset{};
    return file && safe_disk_file(file.h, false) &&
           LockFileEx(file.h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset);
}

bool valid_note(std::string_view text) {
    try {
        for (auto c : wide(text)) {
            if (c <= 0x1f || (c >= 0x7f && c <= 0x9f) || c == 0x00ad || c == 0x061c ||
                (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
                (c >= 0x2060 && c <= 0x206f) || c == 0xfeff) return false;
        }
        return true;
    } catch (const std::invalid_argument&) { return false; }
}

std::string normalize_words(std::string_view text, bool fold) {
    std::wstring value;
    try { value = wide(text); } catch (const std::invalid_argument&) { return {}; }
    if (value.empty()) return {};
    if (fold) {
        const int n = static_cast<int>(value.size());
        const int m = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value.data(), n,
                                    nullptr, 0, nullptr, nullptr, 0);
        if (m <= 0) return {};
        std::wstring lower(m, L'\0');
        if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, value.data(), n,
                           lower.data(), m, nullptr, nullptr, 0)) return {};
        const int size = NormalizeString(NormalizationD, lower.data(), m, nullptr, 0);
        if (size <= 0) return {};
        value.resize(size);
        const int normalized = NormalizeString(NormalizationD, lower.data(), m, value.data(), size);
        if (normalized <= 0) return {};
        value.resize(normalized);
    }
    std::wstring result;
    bool gap = false, word = false;
    for (auto c : value) {
        WORD base = 0, details = 0;
        if (!GetStringTypeW(CT_CTYPE1, &c, 1, &base) || !GetStringTypeW(CT_CTYPE3, &c, 1, &details)) return {};
        if (fold && (details & C3_NONSPACING)) continue;
        if (fold && c == 0x2019) c = L'\'';
        if ((base & C1_SPACE) || (fold && c != L'\'' && c != L'-' && (base & C1_PUNCT))) {
            gap = !result.empty();
            continue;
        }
        if (gap) result.push_back(L' ');
        gap = false;
        result.push_back(c);
        word |= (base & (C1_ALPHA | C1_DIGIT)) != 0;
    }
    return word ? utf8(result) : std::string{};
}

}  // namespace ecu::win
