#include "ecu_cli.hpp"
#include "ecu_hub.hpp"
#include "ecu_json.hpp"
#include "ecu_live.hpp"
#include "ecu_notes.hpp"
#include "ecu_planner.hpp"
#include "ecu_point.hpp"

#ifdef _WIN32
#include "ecu_win_test.hpp"
#include "ecu_ws.hpp"
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using ecu::json::Value;

class MockSSEServer {
public:
    MockSSEServer() {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(fd_ != ecu::invalid_socket);
        int one = 1;
#ifdef _WIN32
        assert(::setsockopt(fd_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                            reinterpret_cast<const char*>(&one), sizeof(one)) == 0);
#else
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
#ifdef _WIN32
        int len = sizeof(addr);
#else
        socklen_t len = sizeof(addr);
#endif
        assert(::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        assert(::listen(fd_, 8) == 0);
        th_ = std::thread([this] { serve(); });
    }

    ~MockSSEServer() {
        stop_.store(true);
#ifdef _WIN32
        ::shutdown(fd_, SD_BOTH);
        ::closesocket(fd_);
#else
        ::shutdown(fd_, SHUT_RDWR);
        ::close(fd_);
#endif
        if (th_.joinable()) th_.join();
    }

    int port() const { return port_; }
    std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/v1"; }

private:
    static void reply(ecu::Socket fd, const std::string& text) {
#ifdef _WIN32
        assert(ecu::ws::send_all(fd, text));
#else
        ::send(fd, text.data(), text.size(), 0);
#endif
    }
    static void close_client(ecu::Socket fd) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
    }
    void serve() {
        while (!stop_.load()) {
            sockaddr_in cli{};
#ifdef _WIN32
            int clen = sizeof(cli);
#else
            socklen_t clen = sizeof(cli);
#endif
            ecu::Socket cfd = ::accept(fd_, reinterpret_cast<sockaddr*>(&cli), &clen);
            if (cfd == ecu::invalid_socket) break;
            std::string req;
            char buf[8192];
            size_t header_end = std::string::npos;
            size_t content_len = 0;
            while (true) {
                auto n = ::recv(cfd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                req.append(buf, static_cast<size_t>(n));
                if (header_end == std::string::npos) {
                    header_end = req.find("\r\n\r\n");
                    if (header_end != std::string::npos) {
                        std::string hdrs = req.substr(0, header_end);
                        for (char& c : hdrs) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        auto cl_pos = hdrs.find("content-length:");
                        if (cl_pos != std::string::npos) {
                            content_len = static_cast<size_t>(std::strtoull(hdrs.c_str() + cl_pos + 15, nullptr, 10));
                        }
                    }
                }
                if (header_end != std::string::npos && req.size() >= header_end + 4 + content_len) {
                    break;
                }
            }
            if (!req.empty()) {
                if (req.find("\"model\":\"custom-strict\"") != std::string::npos &&
                    req.find("\"max_tokens\"") != std::string::npos) {
                    std::string body = "{\"error\":{\"message\":\"Unsupported parameter: 'max_tokens' is not supported with this model. Use 'max_completion_tokens' instead.\"}}";
                    std::ostringstream oss;
                    oss << "HTTP/1.1 400 Bad Request\r\n"
                        << "Content-Type: application/json\r\n"
                        << "Content-Length: " << body.size() << "\r\n"
                        << "Connection: close\r\n\r\n"
                        << body;
                    std::string resp = oss.str();
                    reply(cfd, resp);
                    close_client(cfd);
                    continue;
                }
                if ((req.find("\"model\":\"gpt-5\"") != std::string::npos || req.find("\"model\":\"gpt-6\"") != std::string::npos)) {
                    assert(req.find("\"max_completion_tokens\"") != std::string::npos);
                    assert(req.find("\"max_tokens\"") == std::string::npos);
                    assert(req.find("\"temperature\"") == std::string::npos);
                }
                int turn = ++calls_;
                std::string sse;
                if (req.find("/v1/messages") != std::string::npos) {
                    // Anthropic SSE format
                    sse = "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"done \\\"anthropic ok\\\"\\n\"}}\n\n"
                          "data: {\"type\":\"message_stop\"}\n\n";
                } else if (req.find("streamGenerateContent") != std::string::npos) {
                    // Gemini SSE format
                    sse = "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"done \\\"gemini ok\\\"\\n\"}]}}]}\n\n";
                } else if (req.find("\"model\":\"route-test\"") != std::string::npos) {
                    assert(req.find("background click") != std::string::npos);
                    // A prefix split over events, a literal token inside a string, an
                    // unprefixed default, then a trailing input that must never run.
                    sse = "data: {\"choices\":[{\"delta\":{\"content\":\"dri\"}}]}\n\n"
                          "data: {\"choices\":[{\"delta\":{\"content\":\"ve press cmd+space\\nbackground type \\\"drive field\\\"\\nmove 5 8\\ndone \\\"ok\\\"\\ndrive click 8 9\"}}]}\n\n"
                          "data: [DONE]\n\n";
                } else if (req.find("\"model\":\"custom-strict\"") != std::string::npos ||
                           (req.find("\"model\":\"gpt-5\"") != std::string::npos || req.find("\"model\":\"gpt-6\"") != std::string::npos)) {
                    sse = "data: {\"choices\":[{\"delta\":{\"content\":\"done \\\"strict ok\\\"\\n\"}}]}\n\n"
                          "data: [DONE]\n\n";
                } else {
                    // OpenAI chat/completions SSE format: turn 1 click, turn 2 done
                    if (turn == 1) {
                        sse = "data: {\"choices\":[{\"delta\":{\"content\":\"click 42 84\\n\"}}]}\n\n"
                              "data: {\"choices\":[{\"delta\":{\"content\":\"wait 10\\n\"}}]}\n\n"
                              "data: [DONE]\n\n";
                    } else {
                        sse = "data: {\"choices\":[{\"delta\":{\"content\":\"done \\\"mock completed\\\"\\n\"}}]}\n\n"
                              "data: [DONE]\n\n";
                    }
                }
                std::ostringstream oss;
                oss << "HTTP/1.1 200 OK\r\n"
                    << "Content-Type: text/event-stream\r\n"
                    << "Cache-Control: no-cache\r\n"
                    << "Content-Length: " << sse.size() << "\r\n"
                    << "Connection: close\r\n\r\n"
                    << sse;
                std::string resp = oss.str();
                reply(cfd, resp);
            }
            close_client(cfd);
        }
    }

    ecu::Socket fd_ = ecu::invalid_socket;
    int port_ = 0;
    std::atomic<bool> stop_{false};
    std::atomic<int> calls_{0};
    std::thread th_;
};

void test_notes_and_cli() {
    namespace fs = std::filesystem;
#ifdef _WIN32
    const auto tmp = ecu::win::app_dir() / L"备注.json";
    ecu::notes::AppNotesStore store(ecu::win::utf8(tmp.native()));
#else
    fs::path tmp = fs::temp_directory_path() / ("ecu_notes_test_" + std::to_string(::getpid()) + ".json");
    fs::remove(tmp);
    ecu::notes::AppNotesStore store(tmp.string());
#endif
    Value a1 = store.add("Safari", "Prefer CMD+L");
    assert(a1.get("ok")->as_bool());
    auto list = store.notes_for("Safari");
    assert(list.size() == 1 && list[0] == "Prefer CMD+L");
    assert(store.notes_for("safari.app") == list);
    assert(store.notes_for("Safari Preview").empty());
    assert(store.add("safari", "Prefer CMD+L").get("ok")->as_bool());
    assert(store.notes_for("Safari") == list);
    std::string line;
    for (unsigned i = 0; i < 200; ++i) line += "中";
    assert(store.add("访达", line).get("ok")->as_bool());
    assert(!store.add("访达", line + "文").get("ok")->as_bool());
    assert(!store.add("访达", "一\n二").get("ok")->as_bool());
    assert(!store.add("访达", "一\u2028二").get("ok")->as_bool());
    assert(store.notes_for("访达") == std::vector<std::string>{line});
    Value rm = store.remove("Safari");
    assert(rm.get("ok")->as_bool());
    assert(store.notes_for("Safari").empty());
    assert(store.notes_for("访达") == std::vector<std::string>{line});
    fs::remove(tmp);
#ifdef _WIN32
    fs::remove(tmp.native() + L".lock");
#else
    fs::remove(tmp.string() + ".lock");
#endif
    // Point URL checks (never echo credentials)
    std::string err;
    assert(ecu::point::validate_dexter_url("ws://127.0.0.1:9999/ws", err));
    assert(!ecu::point::validate_dexter_url("ws://user:pass@127.0.0.1:9999/ws", err));
    assert(!ecu::point::validate_dexter_url("https://127.0.0.1:9999/ws", err));
    assert(!ecu::point::validate_dexter_url("ws://127.0.0.1:9999/bad", err));

    // Speech model status & remove without network
#ifdef _WIN32
    auto mdir = ecu::win::app_dir() / L"模型";
    ecu::win::test::set(L"EX_C_USE_MODELS_DIR", mdir.native());
#else
    fs::path mdir = fs::temp_directory_path() / ("ecu_models_test_" + std::to_string(::getpid()));
    fs::remove_all(mdir);
    ::setenv("EX_C_USE_MODELS_DIR", mdir.c_str(), 1);
#endif
    char arg_status[] = "status";
    char* argv_status[] = {arg_status};
    assert(ecu::cli::run_speech_model(1, argv_status) == 0);
    char arg_check[] = "check";
    char* argv_upd[] = {arg_check};
    assert(ecu::cli::run_update(1, argv_upd) == 0);
    fs::remove_all(mdir);
}

void test_live_controller_fake() {
    std::vector<std::pair<std::string, Value>> events;
    ecu::live::LiveCallbacks cb;
    cb.emit = [&](const std::string& type, const Value& data) {
        events.emplace_back(type, data);
    };
    cb.privacy_held = [] { return false; };
    ecu::live::LiveController live(std::move(cb));
    live.start("fake:demo", false);
    assert(live.is_active());
    assert(events.size() >= 2);
    assert(events[0].first == "live.state" && events[0].second.get("on")->as_bool());
    assert(events[1].first == "live.transcript");
    live.stop(true);
    assert(!live.is_active());
    assert(events.back().first == "live.state" && !events.back().second.get("on")->as_bool());
}

void test_planner_sse_backends() {
    MockSSEServer srv;
#ifdef _WIN32
    ecu::win::test::set(L"OPENAI_API_KEY", ecu::win::wide(ecu::crypto::random_hex(16)));
#else
    ::setenv("OPENAI_API_KEY", "test-key", 1);
#endif
#ifdef _WIN32
    ecu::win::test::set(L"OPENAI_BASE_URL", ecu::win::wide(srv.base_url()));
#else
    ::setenv("OPENAI_BASE_URL", srv.base_url().c_str(), 1);
#endif

    ecu::planner::TaskRequest req;
    req.task_id = 1;
    req.text = "Click target and finish";
    req.provider_spec = "openai:gpt-test";
    req.max_turns = 5;
    req.max_seconds = 10;

    std::vector<std::string> executed;
    ecu::planner::PlannerHost host;
    host.observe = [](std::string&) -> std::optional<ecu::planner::FrameSnapshot> {
        ecu::planner::FrameSnapshot snap;
        snap.seq = 1;
        snap.width = 1280;
        snap.height = 800;
        snap.jpeg_b64 = "/9j/4AAQSkZJRg==";
        snap.target_app = "TestApp";
        snap.changed = true;
        return snap;
    };
    host.execute_line = [&](const std::string& line, const std::string& mode) {
        executed.push_back(line);
        assert(mode == req.mode);
        return ecu::planner::ActionReply{ecu::planner::ActionReply::State::executed, line + " (ok)", true};
    };
    host.on_progress = [](const std::string&, const std::string&, int) {};
    host.on_say = [](const std::string&) {};

    std::atomic<bool> cancel{false};
    auto res = ecu::planner::run_task_loop(req, host, cancel);
    assert(res.status == "done");
    assert(res.summary == "mock completed");
    assert(res.turns == 2);
    assert(executed.size() == 2 && executed[0] == "click 42 84" && executed[1] == "wait 10");

    {
        using Reply = ecu::planner::ActionReply;
        auto auto_req = req;
        auto_req.mode = "auto";
        auto_req.provider_spec = "openai:route-test";
        auto auto_host = host;
        std::vector<std::string> routed;
        Reply::State outcome = Reply::State::executed;
        auto_host.execute_line = [&](const std::string& line, const std::string& mode) {
            routed.push_back(mode + ":" + line);
            return Reply{outcome, "反馈", false};
        };
        assert(ecu::planner::build_system_prompt(200, 120, "background", {}).find("drive press") == std::string::npos);
        assert(ecu::planner::run_task_loop(auto_req, auto_host, cancel).status == "done");
        assert((routed == std::vector<std::string>{"drive:press cmd+space", "background:type \"drive field\"", "background:move 5 8"}));
        outcome = Reply::State::interrupted;
        routed.clear();
        assert(ecu::planner::run_task_loop(auto_req, auto_host, cancel).status == "stopped");
        assert(routed.size() == 1);
        outcome = Reply::State::refused;
        routed.clear();
        const auto rejected = ecu::planner::run_task_loop(auto_req, auto_host, cancel);
        assert(rejected.status == "stopped" && rejected.turns == 2 && routed.size() == 2);
    }

    // Anthropic SSE single turn
#ifdef _WIN32
    ecu::win::test::set(L"ANTHROPIC_API_KEY", ecu::win::wide(ecu::crypto::random_hex(16)));
#else
    ::setenv("ANTHROPIC_API_KEY", "test-ant", 1);
#endif
    std::string ant_url = "http://127.0.0.1:" + std::to_string(srv.port());
#ifdef _WIN32
    ecu::win::test::set(L"ANTHROPIC_BASE_URL", ecu::win::wide(ant_url));
#else
    ::setenv("ANTHROPIC_BASE_URL", ant_url.c_str(), 1);
#endif
    auto spec_ant = ecu::planner::resolve_provider("anthropic:claude-test");
    std::string ant_full;
    std::vector<std::string> ant_lines;
    ecu::planner::FrameSnapshot snap;
    snap.seq = 1;
    snap.width = 800;
    snap.height = 600;
    snap.jpeg_b64 = "AA==";
    Value msgs = Value::array();
    Value um = Value::object();
    um["role"] = "user";
    um["content"] = "hi";
    msgs.as_array().push_back(um);
    std::string err = ecu::planner::stream_model_turn(
        spec_ant, "sys", msgs, snap,
        [&](const std::string& l) { ant_lines.push_back(l); return true; },
        cancel, &ant_full);
    assert(err.empty());
    assert(!ant_lines.empty() && ant_lines[0] == "done \"anthropic ok\"");

    // Gemini SSE single turn
#ifdef _WIN32
    ecu::win::test::set(L"GEMINI_API_KEY", ecu::win::wide(ecu::crypto::random_hex(16)));
#else
    ::setenv("GEMINI_API_KEY", "test-gem", 1);
#endif
    std::string gem_url = "http://127.0.0.1:" + std::to_string(srv.port());
#ifdef _WIN32
    ecu::win::test::set(L"GEMINI_BASE_URL", ecu::win::wide(gem_url));
#else
    ::setenv("GEMINI_BASE_URL", gem_url.c_str(), 1);
#endif
    auto spec_gem = ecu::planner::resolve_provider("gemini:gemini-2.5-flash");
    std::vector<std::string> gem_lines;
    err = ecu::planner::stream_model_turn(
        spec_gem, "sys", msgs, snap,
        [&](const std::string& l) { gem_lines.push_back(l); return true; },
        cancel, nullptr);
    assert(err.empty());
    assert(!gem_lines.empty() && gem_lines[0] == "done \"gemini ok\"");

    // GPT-5 和 GPT-6 均使用 max_completion_tokens 并省略 temperature。
    for (auto provider : {"openai:gpt-5", "openai:gpt-6"}) {
        auto spec_g5 = ecu::planner::resolve_provider(provider);
        std::vector<std::string> lines5;
        err = ecu::planner::stream_model_turn(
            spec_g5, "sys", msgs, snap,
            [&](const std::string& l) { lines5.push_back(l); return true; },
            cancel, nullptr);
        assert(err.empty());
        assert(!lines5.empty() && lines5[0] == "done \"strict ok\"");
    }

    // Reactive HTTP 400 retry swapping max_tokens -> max_completion_tokens for custom relay
    {
        auto spec_strict = ecu::planner::resolve_provider("openrouter:custom-strict");
        spec_strict.base_url = srv.base_url();
        spec_strict.api_key = "test-key";
        std::vector<std::string> lines_strict;
        err = ecu::planner::stream_model_turn(
            spec_strict, "sys", msgs, snap,
            [&](const std::string& l) { lines_strict.push_back(l); return true; },
            cancel, nullptr);
        assert(err.empty());
        assert(!lines_strict.empty() && lines_strict[0] == "done \"strict ok\"");
    }
}

}  // namespace

int main() {
#ifdef _WIN32
    ecu::win::test::Root scratch;
#endif
    test_notes_and_cli();
    test_live_controller_fake();
    test_planner_sse_backends();
    std::cout << "test_ecu_planner PASS\n";
    return 0;
}
