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
#include <unistd.h>

namespace {
std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

int run_serve(int argc, char** argv) {
    ecu::hub::HubConfig cfg;
    for (int i = 0; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) cfg.host = argv[++i];
        else if (arg == "--port" && i + 1 < argc) cfg.port = std::atoi(argv[++i]);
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
    }
    if (!cfg.stt.empty() && !ecu::speech::supported(cfg.stt)) {
        std::cerr << "不支持该本地转写模型。\n";
        return 1;
    }
    try { cfg.stt_language = ecu::speech::normalize_language(cfg.stt_language); }
    catch (const ecu::speech::Error& e) { std::cerr << e.what() << "\n"; return 1; }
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

    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    ecu::hub::Hub hub(cfg);
    std::string err;
    if (!hub.start(&err)) {
        std::cerr << "ecu-hub failed: " << err << "\n";
        return 1;
    }
    // Exit cleanly when the parent app closes our stdin pipe (crash safety).
    std::thread stdin_watcher([] {
        char buf[64];
        while (::read(STDIN_FILENO, buf, sizeof(buf)) > 0) {}
        g_stop.store(true);
    });
    stdin_watcher.detach();
    while (!g_stop.load()) {
        ::usleep(50'000);
    }
    hub.stop();
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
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
