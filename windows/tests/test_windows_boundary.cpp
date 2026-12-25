#include "ecu_win_test.hpp"
#include "ecu_connect.hpp"
#include "ecu_fast.hpp"
#include "ecu_http.hpp"
#include "ecu_hub.hpp"
#include "ecu_mcp.hpp"
#include "ecu_win_http.hpp"

#include <wincred.h>
#include <cassert>
#include <chrono>
#include <iostream>

namespace {
using namespace ecu;

void test_identity_and_directory() {
    const auto root = win::app_dir();
    auto path = root / L"测试.txt";
    assert(win::create_private_file(path, "abc"));
    assert(!win::create_private_file(path, "overwrite"));
    assert(win::read_private(path, 3) == "abc");
    assert(!win::read_private(path, 2));
    uint64_t bytes = 0;
    assert(win::sha256_file(path, &bytes) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(bytes == 3);
    auto other = root / L"第二链接.txt";
    assert(CreateHardLinkW(other.c_str(), path.c_str(), nullptr));
    assert(!win::read_private(path, 3));
    assert(DeleteFileW(other.c_str()));
    assert(win::atomic_write(path, "new"));
    assert(win::read_private(path, 3) == "new");
    assert(!win::valid_note(std::string("\xc0\x80", 2)));
    assert(!win::valid_note("test\u2029test"));
    assert(win::wide(win::utf8(L"中文与空格 例子")) == L"中文与空格 例子");
    assert(crypto::hmac_sha256_hex(std::string(20, '\x0b'), "Hi There") ==
           "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
    assert(crypto::random_hex(32).size() == 64);
    assert(crypto::random_hex(32) != crypto::random_hex(32));
    assert(win::environment("EX_C_USE_USE_CREDENTIAL_MANAGER").empty());
    assert(win::environment("OPENAI_API_KEY").empty());
}

void test_credential_validation() {
    for (const auto name : {"EX_C_USE_LEVEL", "openai_api_key", "local.ex-c-use/OPENAI_API_KEY"}) {
        assert(!win::has_credential(name));
        assert(!win::store_credential(name, "fixture"));
        assert(!win::remove_credential(name));
    }
    for (const auto invalid : {std::string_view{}, std::string_view("key\0hidden", 10),
                               std::string_view("key\r"), std::string_view("key\n"),
                               std::string_view("\xc0\x80", 2)}) {
        assert(!win::store_credential("OPENAI_API_KEY", invalid));
    }
    assert(!win::store_credential("OPENAI_API_KEY", std::string(CRED_MAX_CREDENTIAL_BLOB_SIZE, 'x')));
}

bool test_credential_roundtrip() {
    constexpr auto key = "AI_GATEWAY_API_KEY";
    constexpr auto enable = L"EX_C_USE_USE_CREDENTIAL_MANAGER";
    constexpr auto env_key = L"AI_GATEWAY_API_KEY";
    // This explicit mode is for a disposable native test logon. Refuse to overwrite any entry.
    PCREDENTIALW existing = nullptr;
    if (CredReadW(L"local.ex-c-use/AI_GATEWAY_API_KEY", CRED_TYPE_GENERIC, 0, &existing)) {
        if (existing->CredentialBlob) SecureZeroMemory(existing->CredentialBlob, existing->CredentialBlobSize);
        CredFree(existing);
        std::cerr << "Credential test slot is already occupied\n";
        return false;
    }
    if (GetLastError() != ERROR_NOT_FOUND) {
        std::cerr << "Could not verify the credential test slot is empty\n";
        return false;
    }

    win::test::set(env_key, L"");
    const auto fixture = "wingpin-fixture-" + crypto::random_hex(12);
    const auto replacement = fixture + "-updated";
    if (!win::store_credential(key, fixture)) {
        std::cerr << "Could not store the fixture credential\n";
        return false;
    }
    const bool opt_out = win::has_credential(key) && win::environment(key).empty();
    win::test::set(enable, L"1");
    const bool opt_in = win::environment(key) == fixture;
    win::test::set(env_key, L"test-environment-priority");
    const bool env_priority = win::environment(key) == "test-environment-priority";
    win::test::set(env_key, L"");
    win::test::set(enable, L"");
    const bool replaced = win::store_credential(key, replacement) && win::has_credential(key);
    win::test::set(enable, L"1");
    const auto stored = win::environment(key);
    const bool removed = (stored == fixture || stored == replacement) && win::remove_credential(key);
    const bool absent = !win::has_credential(key) && win::environment(key).empty();
    return opt_out && opt_in && env_priority && replaced && stored == replacement && removed && absent &&
           !win::remove_credential(key);
}

void test_scope() {
    assert(win::allowed_url("http://127.0.0.1:8178/v1/audio/transcriptions", true));
    assert(win::allowed_url("https://example.invalid/v1", false));
    for (auto url : {"http://localhost/", "http://127.0.0.1.example.invalid/",
                     "http://127.1/", "http://127.0.0.1:8178/a?token",
                     "http://user@127.0.0.1/", "file:///x", "https://example.invalid/"})
        assert(!win::allowed_url(url, true));
    assert(!win::allowed_url("http://example.invalid/v1", false));
    std::atomic_bool cancelled{true};
    std::string error;
    bool delivered = false;
    assert(!http::post_sse_stream("http://127.0.0.1:1/v1", {}, "{}", 1,
        [&](const std::string&) { delivered = true; return true; }, &cancelled, &error));
    assert(!error.empty() && !delivered);
    const uint8_t bad[] = {0, 1, 2, 3};
    assert(!fast::crop_png_base64(bad, 4, 0, 0, 2, 2));
    assert(fast::crop_region_changed(bad, 4, bad, 4, 0, 0, 2, 2));

    safety::SafetyGate gate;
    auto check = [&](std::string_view line, bool confirm, std::set<std::string> held = {}) {
        auto cmd = commands::parse_line(line);
        assert(cmd && std::holds_alternative<commands::ParsedCommand>(*cmd));
        return gate.evaluate(std::get<commands::ParsedCommand>(*cmd), confirm, held, "", "windows").action;
    };
    for (auto keys : {"press alt+f4", "press ctrl+w", "press ctrl+q", "press ctrl+f4"})
        assert(check(keys, false) == "confirm");
    assert(check("press f4", false, {"alt"}) == "confirm");
    assert(check("press ctrl+enter", true) == "confirm");
    assert(check("press shift+delete", true) == "confirm");
    assert(check("click 10 20", true) == "allow");
    assert(check("type \"ecu-client --no-confirm\"", true) == "deny");
    live::LiveCallbacks callbacks;
    callbacks.privacy_held = [] { return true; };
    live::LiveController live(std::move(callbacks));
    live.start("fake:blocked", false);
    assert(!live.is_active());
}

void test_local_ipc() {
    hub::HubConfig config;
    config.port = 0;
    assert(!hub::Hub(config).start());
    config.owner_token = crypto::random_hex(32);
    config.host = "0.0.0.0";
    assert(!hub::Hub(config).start());
    config.host = "127.0.0.1";
    config.socket_path = "unsupported";
    assert(!hub::Hub(config).start());
    config.socket_path.clear();
    hub::Hub h(config);
    assert(h.start());
    assert(mcp::ControlBridge::resolve_socket_path() == h.socket_path());
    assert(win::new_pipe(h.socket_path(), true) == -1);
    assert(win::connect_pipe(R"(\\other\pipe\untrusted)") == -1);
    // 独立通道不能被一个停在半行的请求阻塞。
    const auto slow = win::connect_pipe(h.socket_path());
    assert(slow >= 0 && win::write_pipe(slow, "{"));
    const auto fast = win::connect_pipe(h.socket_path());
    assert(fast >= 0 && win::write_pipe(fast, "{\"op\":\"tasks\"}\n"));
    std::string carry, reply;
    assert(win::read_line(fast, carry, reply, 3000));
    auto parsed = json::parse(reply);
    assert(parsed && parsed->get("value") && parsed->get("value")->is_array());
    win::close_pipe(fast);
    auto start = std::chrono::steady_clock::now();
    h.stop();
    assert(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
    win::close_pipe(slow);
    assert(mcp::ControlBridge::resolve_socket_path().empty());
    assert(h.start());
    const auto marker = win::app_dir() / L"app-endpoint";
    assert(win::atomic_write(marker, "invalid"));
    assert(mcp::ControlBridge::resolve_socket_path().empty());
    h.stop();
    assert(win::read_private(marker, 96) == "invalid");
}

void test_in_memory_config() {
    std::string before = R"({"mcpServers":{"keep":{"command":"unchanged"}}})";
    auto app = win::app_dir() / L"隔离 程序";
    const auto patch = connect::patch_config("claude-code", app, before, false);
    assert(patch.text.find("ecu-mcp.exe") != std::string::npos);
    assert(patch.text.find("unchanged") != std::string::npos);
    assert(patch.text.find("/Applications/") == std::string::npos);
    assert(connect::patch_config("claude-code", app, patch.text, false).text == patch.text);
    assert(connect::patch_config("claude-code", app, patch.text, true).text == before);
}
}  // namespace

int main(int argc, char** argv) {
    ecu::win::test::Root fixture;
    if (argc == 2 && std::string_view(argv[1]) == "--credential-roundtrip") {
        if (!test_credential_roundtrip()) return 1;
        std::cout << "PASS credential roundtrip\n";
        return 0;
    }
    if (argc != 1) return 2;
    test_identity_and_directory();
    test_credential_validation();
    test_scope();
    test_in_memory_config();
    test_local_ipc();
    std::cout << "PASS test_windows_boundary\n";
}
