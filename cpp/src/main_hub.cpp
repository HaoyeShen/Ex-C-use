#include "ecu_cli.hpp"
#include "ecu_hub.hpp"
#include "ecu_notes.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#ifdef _WIN32
#include "ecu_win.hpp"
#include <charconv>
#include <io.h>
#include <fcntl.h>
#else
#include <unistd.h>
#endif

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

int run_serve(int argc, char** argv) {
    ecu::hub::HubConfig cfg;
    for (int i = 0; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) cfg.host = argv[++i];
#ifdef _WIN32
        else if (arg == "--port" && i + 1 < argc) {
            const std::string_view value(argv[++i]);
            const auto end = value.data() + value.size();
            auto result = std::from_chars(value.data(), end, cfg.port);
            if (result.ec != std::errc{} || result.ptr != end || cfg.port < 0 || cfg.port > 65535) {
                std::cerr << "端口必须是 0 至 65535 之间的整数。\n";
                return 1;
            }
        }
#else
        else if (arg == "--port" && i + 1 < argc) cfg.port = std::atoi(argv[++i]);
#endif
        else if (arg == "--socket" && i + 1 < argc) cfg.socket_path = argv[++i];
        else if (arg == "--ready-file" && i + 1 < argc) cfg.ready_file = argv[++i];
        else if (arg == "--app-provider" && i + 1 < argc) cfg.provider = argv[++i];
        else if (arg == "--stt" && i + 1 < argc) cfg.stt = argv[++i];
        else if (arg == "--stt-language" && i + 1 < argc) cfg.stt_language = argv[++i];
        else if (arg == "--stt" || arg == "--stt-language") {
            std::cerr << "缺少语音选项的参数。\n";
            return 1;
        }
        else if (arg == "--drive-allowed" || arg == "--drive-consent") cfg.drive_allowed = true;
#ifdef _WIN32
        else if (arg == "--display-allowed") cfg.display_allowed = true;
        else {
            std::cerr << "服务参数无效或缺少参数值。\n";
            return 1;
        }
#endif
    }
    if (!cfg.stt.empty() && !ecu::speech::supported(cfg.stt)) {
        std::cerr << "不支持该本地转写模型。\n";
        return 1;
    }
    try { cfg.stt_language = ecu::speech::normalize_language(cfg.stt_language); }
    catch (const ecu::speech::Error& e) { std::cerr << e.what() << "\n"; return 1; }
#ifdef _WIN32
    if (cfg.provider.empty() || cfg.provider == "archive-external:external") {
        const auto provider = ecu::win::environment("EX_C_USE_PROVIDER");
        if (!provider.empty()) cfg.provider = provider;
    }
    cfg.owner_token = ecu::win::environment("EX_C_USE_OWNER_TOKEN");
    if (cfg.ready_file.empty()) cfg.ready_file = ecu::win::environment("EX_C_USE_READY_FILE");
#else
    if (cfg.provider.empty() || cfg.provider == "archive-external:external") {
        if (const char* env_p = std::getenv("EX_C_USE_PROVIDER"); env_p && *env_p) {
            cfg.provider = env_p;
        }
    }
    if (const char* tok = std::getenv("EX_C_USE_OWNER_TOKEN")) {
        if (std::strlen(tok) >= 32) cfg.owner_token = tok;
    }
    if (const char* rf = std::getenv("EX_C_USE_READY_FILE")) {
        if (cfg.ready_file.empty()) cfg.ready_file = rf;
    }
#endif
#ifdef _WIN32
    if (!cfg.stt.empty() && ecu::cli::is_local_model(cfg.stt) && !ecu::speech::runtime_available()) {
        std::cerr << "此构建未启用 ONNX 语音运行时。\n";
        return 1;
    }
#else
    std::signal(SIGPIPE, SIG_IGN);
#endif
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    ecu::hub::Hub hub(cfg);
    std::string err;
    if (!hub.start(&err)) {
#ifdef _WIN32
        std::cerr << "无法启动本机服务。" << err << "\n";
#else
        std::cerr << "ecu-hub failed: " << err << "\n";
#endif
        return 1;
    }
    // Exit cleanly when the parent app closes our stdin pipe (crash safety).
    std::thread stdin_watcher([] {
        char buf[64];
#ifdef _WIN32
        while (::_read(::_fileno(stdin), buf, sizeof(buf)) > 0) {}
#else
        while (::read(STDIN_FILENO, buf, sizeof(buf)) > 0) {}
#endif
        g_stop.store(true);
    });
    stdin_watcher.detach();
    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    hub.stop();
    return 0;
}
}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** wide_args) try {
    std::vector<std::string> strings;
    std::vector<char*> args;
    strings.reserve(argc);
    for (int i = 0; i < argc; ++i) strings.push_back(ecu::win::utf8(wide_args[i]));
    for (auto& arg : strings) args.push_back(arg.data());
    args.push_back(nullptr);
    char** argv = args.data();
    SetConsoleOutputCP(CP_UTF8);
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#else
int main(int argc, char** argv) {
#endif
    if (argc > 1) {
        std::string sub = argv[1];
        if (sub == "notes") {
            return ecu::notes::run_cli(argc - 2, argv + 2);
        }
        if (sub == "update") {
            return ecu::cli::run_update(argc - 2, argv + 2);
        }
        if (sub == "speech-model") {
            return ecu::cli::run_speech_model(argc - 2, argv + 2);
        }
        if (sub == "serve") {
            return run_serve(argc - 2, argv + 2);
        }
    }
    return run_serve(argc - 1, argv + 1);
}
#ifdef _WIN32
catch (...) {
    std::cerr << "无法安全读取启动参数或本机配置。\n";
    return 1;
}
#endif
