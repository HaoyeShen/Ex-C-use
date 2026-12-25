#pragma once

#include "ecu_win.hpp"
#include "ecu_crypto.hpp"
#include <cassert>

namespace ecu::win::test {
inline void set(const wchar_t* name, const std::wstring& value) {
    assert(_wputenv_s(name, value.c_str()) == 0);
    if (value.empty()) {
        SetEnvironmentVariableW(name, nullptr);
        assert(GetEnvironmentVariableW(name, nullptr, 0) == 0);
    } else {
        assert(SetEnvironmentVariableW(name, value.c_str()));
    }
}
inline void set_env(const char* name, const char* value) {
    set(wide(name).c_str(), value ? wide(value) : L"");
}

// 每个测试进程只操作自己的随机目录。不接入用户的 Hub、模型、凭据或客户端配置。
struct Root {
    std::filesystem::path path;
    Root() {
        assert(winsock());
        path = std::filesystem::temp_directory_path() / (L"ECU-隔离-" + wide(crypto::random_hex(12)));
        PrivateSecurity acl;
        assert(CreateDirectoryW(path.c_str(), &acl.sa));
        for (auto name : {L"APPDATA", L"LOCALAPPDATA", L"HOME", L"TMP", L"TEMP", L"USERPROFILE"})
            set(name, path.native());
        for (auto name : {L"EX_C_USE_PORT", L"EX_C_USE_PROVIDER", L"EX_C_USE_BASE_URL",
                          L"EX_C_USE_OWNER_TOKEN", L"EX_C_USE_READY_FILE", L"EX_C_USE_DEXTER_URL",
                          L"EX_C_USE_MODELS_DIR", L"EX_C_USE_WHISPER_LOCAL_BASE_URL",
                          L"OPENAI_BASE_URL", L"ANTHROPIC_BASE_URL", L"GEMINI_BASE_URL",
                          L"OPENAI_API_KEY", L"ANTHROPIC_API_KEY", L"GOOGLE_API_KEY", L"OPENROUTER_API_KEY",
                          L"GEMINI_API_KEY", L"EX_C_USE_USE_CREDENTIAL_MANAGER"}) set(name, L"");
        assert(app_dir().parent_path() == path);
    }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
    ~Root() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        assert(!ec);
    }
};
}  // namespace ecu::win::test
