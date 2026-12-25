#include "ecu_cli.hpp"
#include "ecu_hub.hpp"
#include "ecu_json.hpp"
#include "ecu_live.hpp"
#include "ecu_live_flow.hpp"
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
    int calls() const { return calls_.load(); }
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
                if (req.find("/v1/messages") != std::string::npos) {
                    assert(req.find("\"max_tokens\":800") != std::string::npos);
                } else {
                    assert(req.find("\"max_tokens\"") == std::string::npos);
                    assert(req.find("\"max_completion_tokens\"") == std::string::npos);
                    assert(req.find("\"max_output_tokens\"") == std::string::npos);
                    assert(req.find("\"maxOutputTokens\"") == std::string::npos);
                    assert(req.find("\"num_predict\"") == std::string::npos);
                }
                if (req.find("\"model\":\"gpt-5\"") != std::string::npos) {
                    assert(req.find("\"max_tokens\"") == std::string::npos);
                    assert(req.find("\"temperature\"") == std::string::npos);
                    assert(req.find("\"detail\":\"high\"") != std::string::npos);
                }
                if (req.find("\"model\":\"gpt-test\"") != std::string::npos) {
                    assert(req.find("\"detail\":\"high\"") != std::string::npos);
                    assert(req.find("\"temperature\":0") != std::string::npos);
                }
                int turn = ++calls_;
                std::string sse;
                if (req.find("\"model\":\"deepseek-flash\"") != std::string::npos) {
                    assert(req.find("PRIVATE_THOUGHT") == std::string::npos);
                    assert(req.find("INVALID_ACTION") == std::string::npos);
                    const auto has = [&](const char* str) { return req.find(str) != std::string::npos; };
                    if (turn == 2 && has("ds-recover")) {
                        assert(has("上一次模型响应中断"));
                        sse = R"(data: {"choices":[{"index":0,"delta":{"content":"do"}}]})" "\n\n"
                              R"(data: {"choices":[{"index":0,"delta":{"content":"ne \"ok\""},"finish_reason":"stop"}]})" "\n\n";
                    } else {
                        sse = R"(data: {"choices":[{"index":0,"delta":{"reasoning_content":"PRIVATE_THOUGHT"},"finish_reason":null}]})" "\n\n"
                              R"(data: {"choices":[{"index":0,"delta":{"content":"click 42 8\nsay \"INVALID_ACTION\"\n"}}]})" "\n\n";
                        if (has("ds-refusal")) {
                            sse += R"(data: {"choices":[{"delta":{"refusal":"secret"},"finish_reason":"stop"}]})" "\n\n";
                        } else if (has("ds-mixed")) {
                            sse += R"(data: {"choices":[{"delta":{"refusal":"secret"},"finish_reason":"length"}]})" "\n\n";
                        } else if (has("ds-partial")) {
                            sse += "data: [DONE]\n\n";
                        } else if (has("ds-index")) {
                            sse += R"(data: {"choices":[{"index":1,"delta":{},"finish_reason":"stop"}]})" "\n\n";
                        } else if (has("ds-delta")) {
                            sse += R"(data: {"choices":[{"delta":false,"finish_reason":"stop"}]})" "\n\n";
                        } else if (has("ds-bad-finish")) {
                            sse += R"(data: {"choices":[{"delta":{},"finish_reason":0}]})" "\n\ndata: [DONE]\n\n";
                        } else if (has("ds-multiple")) {
                            sse += R"(data: {"choices":[{"delta":{},"finish_reason":"stop"},{"delta":{}}]})" "\n\n";
                        } else if (has("ds-invalid")) {
                            sse += "data: {bad\n\n";
                        } else if (!has("ds-eof")) {
                            std::string reason = has("ds-busy") ? "insufficient_system_resource" :
                                has("ds-filter") ? "content_filter" : has("ds-aborted") ? "aborted" :
                                has("ds-tool") ? "tool_calls" : has("ds-unknown") ? "PRIVATE_THOUGHT" : "length";
                            sse += "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"" + reason + "\"}]}\n\n";
                        }
                    }
                } else if (req.find("\"model\":\"incomplete-test\"") != std::string::npos) {
                    sse = R"(data: {"choices":[{"delta":{"content":"click 42 8"}}]})" "\n\n";
                } else if (req.find("\"model\":\"refused-test\"") != std::string::npos) {
                    sse = R"(data: {"choices":[{"delta":{"content":"click 42 8"},"finish_reason":"length"}]})" "\n\n";
                } else if (req.find("\"model\":\"invalid-test\"") != std::string::npos) {
                    sse = R"(data: {"choices":[{"delta":{"content":"click 42 8"}}]})" "\n\n"
                          "data: {broken\n\ndata: [DONE]\n\n";
                } else if (req.find("/v1/messages") != std::string::npos) {
                    // Anthropic SSE format
                    sse = "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"done \\\"anthropic ok\\\"\\n\"}}\n\n"
                          "data: {\"type\":\"message_stop\"}\n\n";
                } else if (req.find("streamGenerateContent") != std::string::npos) {
                    // Gemini SSE format
                    sse = "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"done \\\"gemini ok\\\"\\n\"}]}}]}\n\n";
                } else if (req.find("\"model\":\"route-test\"") != std::string::npos &&
                           req.find("已操作，请根据更新后的画面核对") != std::string::npos) {
                    assert(req.find("drive click 8 9") == std::string::npos);
                    sse = "data: {\"choices\":[{\"delta\":{\"content\":\"done \\\"ok\\\"\"},\"finish_reason\":\"stop\"}]}\n\n";
                } else if (req.find("\"model\":\"route-test\"") != std::string::npos) {
                    assert(req.find("background click") != std::string::npos);
                    // A prefix split over events, a literal token inside a string, an
                    // unprefixed default, then a trailing input that must never run.
                    sse = "data: {\"choices\":[{\"delta\":{\"content\":\"dri\"}}]}\n\n"
                          "data: {\"choices\":[{\"delta\":{\"content\":\"ve press cmd+space\\nbackground type \\\"drive field\\\"\\nmove 5 8\\ndone \\\"ok\\\"\\ndrive click 8 9\"}}]}\n\n"
                          "data: [DONE]\n\n";
                } else if (req.find("\"model\":\"el-test\"") != std::string::npos) {
                    if (req.find("执行结果：") != std::string::npos) {
                        sse = "data: {\"choices\":[{\"delta\":{\"content\":\"done \\\"el ok\\\"\\n\"},\"finish_reason\":\"stop\"}]}\n\n"
                              "data: [DONE]\n\n";
                    } else {
                        assert(req.find("[原生控件表 table=tbl_e9") != std::string::npos);
                        assert(req.find("#7 Button") != std::string::npos);
                        sse = "data: {\"choices\":[{\"delta\":{\"content\":\"press #7\\nclick 42 84\\n\"},\"finish_reason\":\"stop\"}]}\n\n"
                              "data: [DONE]\n\n";
                    }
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

void test_live_backpressure() {
    using namespace std::chrono_literals;
    using Flow = ecu::live::MediaFlow;
    Flow flow;
    const auto start = Flow::Time{} + 20s;
    const std::vector<uint8_t> packet(1920, 17); // 40 ms, mono PCM16
    assert(flow.begin_image(start, 2s));
    assert(!flow.begin_image(start + 1s, 2s));
    assert(!flow.begin_audio(start + 40ms, packet.data(), packet.size()));
    assert(!flow.begin_audio(start + 80ms, packet.data(), packet.size()));
    assert(flow.deadline() == start + Flow::timeout);
    auto next = flow.complete(true, start + 95ms, true);
    assert(next.size() == 2 * packet.size() && next.front() == 17 && next.back() == 17);
    assert(flow.buffered() == 0 && flow.deadline() == start + 95ms + Flow::timeout);
    assert(flow.complete(false, start + 100ms, true).empty());
    assert(!flow.deadline());
    // Original 64 packet ceiling was reached even if a single large image stalled.
    assert(flow.begin_image(start + 2s, 2s));
    for (int n = 0; n != 80; ++n) {
        assert(!flow.begin_audio(start + 2s + n * 40ms, packet.data(), packet.size()));
        assert(flow.buffered() <= Flow::max_bytes);
    }
    assert(flow.complete(true, start + 5200ms, true).empty());
    assert(!flow.begin_image(start + 5400ms, 2s)); // let speech recover first
    assert(flow.begin_audio(start + 5400ms, packet.data(), packet.size()));
    assert(!flow.begin_audio(start + 5420ms, packet.data(), packet.size()));
    flow.discard();  // privacy epoch change
    assert(flow.complete(false, start + 5440ms, true).empty());
    assert(!flow.deadline());
    assert(flow.begin_audio(start + 11s, packet.data(), packet.size()));
    assert(flow.begin_image(start + 11005ms, 2s));
    assert(!flow.begin_audio(start + 11015ms, packet.data(), packet.size()));
    assert(flow.complete(true, start + 11020ms, false).empty());
    assert(flow.buffered() == 0);
    assert(flow.complete(false, start + 11040ms, true).empty());
    assert(!flow.deadline() && !flow.expired(start + 60s));

    // The first unfinished write owns the deadline even if the completion
    // handler runs before a delayed watchdog.
    assert(flow.begin_audio(start + 70s, packet.data(), packet.size()));
    assert(flow.begin_image(start + 70s + 10ms, 2s));
    assert(!flow.expired(start + 78s - 1ms));
    assert(flow.expired(start + 78s));
    flow = Flow{};  // close and reconnect
    assert(!flow.expired(start + 80s) && flow.buffered() == 0);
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
    host.execute_line = [&](const std::string& line, const std::string& mode, const std::string&, const ecu::planner::BrowserGuard*) {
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
    const auto prompt = ecu::planner::build_system_prompt(1280, 800, req.mode, {});
    assert(prompt.find("不追加 observe") != std::string::npos);
    assert(prompt.find("最新图证实全部目标") != std::string::npos);
    assert(prompt.find("不代替用户确认") != std::string::npos);
    assert(prompt.find("0–1000") != std::string::npos);
#ifdef _WIN32
    assert(prompt.find("DY>0") != std::string::npos && prompt.find("control") != std::string::npos);
    assert(prompt.find("press #N") != std::string::npos);
    assert(prompt.find("press ctrl+l") != std::string::npos);
#else
    assert(prompt.find("DY>0") != std::string::npos && prompt.find("cmd") != std::string::npos);
    assert(prompt.find("open \"应用名\"") != std::string::npos);
    assert(prompt.find("press #N") != std::string::npos);
    assert(prompt.find("press cmd+l") != std::string::npos);
#endif
    assert(prompt.find("press return") != std::string::npos);
    assert(prompt.find("地址栏") != std::string::npos);
    {
        using ecu::planner::build_system_prompt;
        const auto dry = build_system_prompt(1280, 800, "dry-run", {});
        assert(dry.find("不可声称已改变桌面") != std::string::npos);
        assert(dry.find("最新图证实全部目标") == std::string::npos);
        ecu::planner::FrameSnapshot form;
        form.app_only = true;
        form.target_app = "Fixture";
        const auto isolated = build_system_prompt(1024, 640, "auto", {}, &form, true);
        for (const auto* marker : {"后台", "drive press", "仅共享一个应用", "只填写", "禁用回车", "第一个未完成",
                                   "本轮没有可用控件表", "回执 ok", "note 会暂停", "不重复提交"})
            assert(isolated.find(marker) != std::string::npos);
        for (const auto* marker : {"open \"", "cmd+space", "press return", "press #N", "Chrome"})
            assert(isolated.find(marker) == std::string::npos);
        form.native_table_id = "new";
        form.native_controls_text = "#1 Continue";
        const auto normal = build_system_prompt(1024, 640, "background", {}, &form);
        assert(normal.find("press #N") != std::string::npos && normal.find("press return") != std::string::npos);
        assert(normal.find("Chrome") == std::string::npos && normal.find("drive ") == std::string::npos);
        const auto guide = build_system_prompt(1024, 640, "guide", {}, &form);
        assert(guide.find("point X Y") != std::string::npos && guide.find("不执行输入") != std::string::npos);
        assert(guide.find("click X Y") == std::string::npos && guide.find("press #N") == std::string::npos);
    }
    assert(executed.size() == 2 && executed[0] == "click 42 84" && executed[1] == "wait 10");

    {
        using Reply = ecu::planner::ActionReply;
        auto auto_req = req;
        auto_req.mode = "auto";
        auto_req.provider_spec = "openai:route-test";
        auto auto_host = host;
        std::vector<std::string> routed;
        Reply::State outcome = Reply::State::executed;
        auto_host.execute_line = [&](const std::string& line, const std::string& mode, const std::string&, const ecu::planner::BrowserGuard*) {
            routed.push_back(mode + ":" + line);
            return Reply{outcome, "反馈", false};
        };
        assert(ecu::planner::build_system_prompt(200, 120, "background", {}).find("drive press") == std::string::npos);
        const auto verified = ecu::planner::run_task_loop(auto_req, auto_host, cancel);
        assert(verified.status == "done" && verified.turns == 2);
        assert((routed == std::vector<std::string>{"drive:press cmd+space", "background:type \"drive field\"", "background:move 5 8"}));
        outcome = Reply::State::interrupted;
        routed.clear();
        const auto halted = ecu::planner::run_task_loop(auto_req, auto_host, cancel);
        assert(halted.status == "stopped" && halted.summary.find("反馈") != std::string::npos);
        assert(routed.size() == 1);
        outcome = Reply::State::refused;
        routed.clear();
        auto refusal_req = auto_req;
        refusal_req.max_turns = ecu::planner::kMaxConsecutiveRefusals + 2;
        const auto rejected = ecu::planner::run_task_loop(refusal_req, auto_host, cancel);
        assert(rejected.status == "stopped" && rejected.turns == ecu::planner::kMaxConsecutiveRefusals &&
               routed.size() == static_cast<size_t>(ecu::planner::kMaxConsecutiveRefusals));
        assert(rejected.summary.find("连续 " + std::to_string(ecu::planner::kMaxConsecutiveRefusals) + " 次未能执行操作") != std::string::npos);
        assert(rejected.summary.find("最后原因：反馈") != std::string::npos);

        // Multiple consecutive safe pre-delivery refusals (e.g. 5 misses) followed by recovery succeed.
        routed.clear();
        int recover_calls = 0;
        auto recover_host = auto_host;
        recover_host.execute_line = [&](const std::string& line, const std::string& mode, const std::string&, const ecu::planner::BrowserGuard*) {
            routed.push_back(mode + ":" + line);
            if (++recover_calls <= 5) {
                return Reply{Reply::State::refused, "stale_target: no visible target window at this point", false};
            }
            return Reply{Reply::State::executed, "已执行", true};
        };
        const auto recovered = ecu::planner::run_task_loop(refusal_req, recover_host, cancel);
        assert(recovered.status == "done" && recovered.turns == 7);
        assert(routed.size() == 8);

        // Custom retry limit (3) pauses on the 3rd consecutive refusal and recovers after 2.
        assert(ecu::planner::clamp_max_consecutive_refusals(0) == ecu::planner::kMaxConsecutiveRefusals);
        assert(ecu::planner::clamp_max_consecutive_refusals(99) == ecu::planner::kMaxAllowedConsecutiveRefusals);
        auto custom_req = auto_req;
        custom_req.max_turns = 8;
        custom_req.max_consecutive_refusals = 3;
        routed.clear();
        const auto custom_stopped = ecu::planner::run_task_loop(custom_req, auto_host, cancel);
        assert(custom_stopped.status == "stopped" && custom_stopped.turns == 3 && routed.size() == 3);
        assert(custom_stopped.summary.find("连续 3 次未能执行操作") != std::string::npos);
        routed.clear();
        int custom_calls = 0;
        auto custom_recover_host = auto_host;
        custom_recover_host.execute_line = [&](const std::string& line, const std::string& mode, const std::string&, const ecu::planner::BrowserGuard*) {
            routed.push_back(mode + ":" + line);
            if (++custom_calls <= 2) {
                return Reply{Reply::State::refused, "stale_target: expected frame 1", false};
            }
            return Reply{Reply::State::executed, "已执行", true};
        };
        const auto custom_recovered = ecu::planner::run_task_loop(custom_req, custom_recover_host, cancel);
        assert(custom_recovered.status == "done" && custom_recovered.turns == 4);
        assert(routed.size() == 5);

        // Native controls #N: verify expected_table is forwarded ONLY for element-ref commands.
        std::vector<std::pair<std::string, std::string>> seen_tables;
        auto el_req = auto_req;
        el_req.provider_spec = "openai:el-test";
        auto el_host = auto_host;
        el_host.observe = [](std::string&) -> std::optional<ecu::planner::FrameSnapshot> {
            ecu::planner::FrameSnapshot s;
            s.seq = 5;
            s.width = 1280;
            s.height = 800;
            s.jpeg_b64 = "/9j/4AAQSkZJRg==";
            s.native_table_id = "tbl_e9";
            s.native_window_label = "TestApp";
            s.native_controls_text = "#7 Button \"Send\" (100,200,80x30)";
            return s;
        };
        el_host.execute_line = [&](const std::string& line, const std::string&, const std::string& table, const ecu::planner::BrowserGuard*) {
            seen_tables.emplace_back(line, table);
            return Reply{Reply::State::executed, "已执行", true};
        };
        const auto el_res = ecu::planner::run_task_loop(el_req, el_host, cancel);
        assert(el_res.status == "done" && el_res.summary == "el ok");
        assert(seen_tables.size() == 2);
        assert(seen_tables[0].first == "press #7" && seen_tables[0].second == "tbl_e9");
        assert(seen_tables[1].first == "click 42 84" && seen_tables[1].second.empty());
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

    // Never interpret a valid-looking coordinate prefix as a complete action.
    for (const auto* name : {"incomplete-test", "refused-test", "invalid-test"}) {
        auto spec = ecu::planner::resolve_provider(std::string("openai:") + name);
        size_t dispatched = 0;
        err = ecu::planner::stream_model_turn(spec, "sys", msgs, snap,
            [&](const std::string&) { ++dispatched; return true; }, cancel, nullptr);
        assert(!err.empty() && dispatched == 0);
    }

    // Strict models omit both optional token limits and temperature.
    {
        auto spec_g5 = ecu::planner::resolve_provider("openai:gpt-5");
        std::vector<std::string> lines5;
        err = ecu::planner::stream_model_turn(
            spec_g5, "sys", msgs, snap,
            [&](const std::string& l) { lines5.push_back(l); return true; },
            cancel, nullptr);
        assert(err.empty());
        assert(!lines5.empty() && lines5[0] == "done \"strict ok\"");
    }

    // A strict relay also receives neither optional output limit.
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

    // Never release pre-termination output. Only a clean, independently
    // observed turn may act after a transient DeepSeek interruption.
    for (const auto& [scenario, diagnostic, count] : std::vector<std::tuple<std::string, std::string, int>>{
        {"ds-recover ds-length", "", 2}, {"ds-recover ds-busy", "", 2},
        {"ds-length", "长度", 2}, {"ds-busy", "繁忙", 2}, {"ds-filter", "过滤", 1},
        {"ds-refusal", "拒绝", 1}, {"ds-aborted", "中止", 1}, {"ds-tool", "工具调用", 1},
        {"ds-partial", "缺少", 1}, {"ds-index", "序号", 1}, {"ds-delta", "格式", 1},
        {"ds-bad-finish", "格式", 1}, {"ds-multiple", "多份", 1}, {"ds-mixed", "拒绝", 1},
        {"ds-unknown", "未知", 1}, {"ds-eof", "正常结束", 1}, {"ds-invalid", "格式", 1}}) {
        MockSSEServer ds;
        ecu::win::test::set_env("DEEPSEEK_BASE_URL", ds.base_url().c_str());
        ecu::win::test::set_env("DEEPSEEK_API_KEY", "fixture");
        auto request = req;
        request.provider_spec = "deepseek:deepseek-flash";
        request.text = scenario;
        request.max_turns = 4;
        auto local = host;
        int obs = 0, refreshed = 0;
        local.require_new_frame = [&](uint64_t seq) { assert(seq == 1); ++refreshed; };
        local.observe = [&](std::string&) {
            auto frame = snap;
            frame.seq = ++obs;
            return std::optional(frame);
        };
        local.on_say = [](const std::string&) { assert(false); };
        local.execute_line = [](const auto&, const auto&, const auto&, const auto*) {
            assert(false);
            return ecu::planner::ActionReply{};
        };
        std::atomic<bool> ds_cancel{false};
        const auto response = ecu::planner::run_task_loop(request, local, ds_cancel);
        assert(ds.calls() == count && obs == count && refreshed == count - 1);
        assert(response.error.find("PRIVATE_THOUGHT") == std::string::npos);
        assert(response.error.find("INVALID_ACTION") == std::string::npos);
        if (diagnostic.empty()) assert(response.status == "done" && response.summary == "ok" && response.reply_kind == "answer");
        else assert(response.status == "error" && response.reply_kind.empty() && response.error.find(diagnostic) != std::string::npos);
    }
    ecu::win::test::set_env("DEEPSEEK_BASE_URL", nullptr);
    ecu::win::test::set_env("DEEPSEEK_API_KEY", nullptr);

    // Gemini CLI harness resolution and offline mock execution
    {
        auto gem_cli = ecu::planner::resolve_provider("gemini-cli:gemini-2.5-pro");
        assert(gem_cli.is_cli_harness());
        assert(gem_cli.vendor == "gemini-cli" && gem_cli.model == "gemini-2.5-pro");
#ifndef _WIN32
        namespace fs = std::filesystem;
        const std::string prev_home = std::getenv("HOME") ? std::getenv("HOME") : "";
        char thome[] = "/private/tmp/ecu-gem-cli.XXXXXX";
        assert(::mkdtemp(thome) != nullptr);
        fs::create_directories(fs::path(thome) / ".local/bin");
        const fs::path fake_gem = fs::path(thome) / ".local/bin/gemini";
        {
            FILE* f = std::fopen(fake_gem.c_str(), "w");
            assert(f != nullptr);
            std::fputs("#!/bin/sh\necho 'done \"gemini-cli ok\"'\n", f);
            std::fclose(f);
            fs::permissions(fake_gem, fs::perms::owner_all);
        }
        ::setenv("HOME", thome, 1);
        std::vector<std::string> cli_lines;
        std::string cli_err = ecu::planner::stream_model_turn(
            gem_cli, "sys", msgs, snap,
            [&](const std::string& l) { cli_lines.push_back(l); return true; },
            cancel, nullptr);
        if (!prev_home.empty()) ::setenv("HOME", prev_home.c_str(), 1);
        std::error_code ec;
        fs::remove_all(thome, ec);
        assert(cli_err.empty());
        assert(!cli_lines.empty() && cli_lines[0] == "done \"gemini-cli ok\"");
#endif
    }
}

}  // namespace

int main() {
#ifdef _WIN32
    ecu::win::test::Root scratch;
#endif
    test_notes_and_cli();
    test_live_backpressure();
    test_live_controller_fake();
    test_planner_sse_backends();
    std::cout << "test_ecu_planner PASS\n";
    return 0;
}
