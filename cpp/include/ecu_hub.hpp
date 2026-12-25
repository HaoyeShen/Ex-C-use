#pragma once

#include "ecu_transport.hpp"

#include "ecu_json.hpp"
#include "ecu_live.hpp"
#include "ecu_notes.hpp"
#include "ecu_planner.hpp"
#include "ecu_point.hpp"
#include "ecu_safety.hpp"
#include "ecu_speech.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ecu::hub {

struct HubConfig {
    std::string host = "127.0.0.1";
    int port = 18765;
    std::string socket_path;    // if empty, ~/.ex-c-use/control-<port>.sock
    std::string owner_token;    // optional owner HMAC secret
    std::string ready_file;     // optional startup notification file
    bool drive_allowed = false;
    bool display_allowed = false;
    std::string provider = "archive-external:external";
    std::string stt;
    std::string stt_language;

    // Default dictation stays local, independently of opt-in Live. An explicitly
    // selected local engine is a privacy lock, including for legacy clients.
    bool allows_live() const { return stt.empty(); }
};

struct FrameEntry {
    uint64_t seq = 0;
    double captured = -1;
    int width = 0;
    int height = 0;
    std::string display;
    int64_t hold_generation = 0;
    std::string jpeg_b64;
    std::string raw_jpeg;
    std::vector<int> changed_rect;  // [x, y, w, h] in frame pixels
    bool captured_after(double earliest) const {
        return earliest < 0 || (width > 0 && height > 0 && captured >= earliest);
    }
};

/// Owner-only local WebSocket + Unix Domain Socket Hub written in C++20.
/// Local WebSocket and Unix socket control service.
class Hub {
public:
    explicit Hub(HubConfig cfg);
    ~Hub();

    Hub(const Hub&) = delete;
    Hub& operator=(const Hub&) = delete;

    /// Binds WebSocket TCP and Unix Domain Socket listeners and starts accepting.
    bool start(std::string* error_out = nullptr);

    /// Stops listeners, closes active sessions, and joins worker threads.
    void stop();

    int bound_port() const { return bound_port_.load(); }
    const std::string& socket_path() const { return socket_path_; }
    bool is_running() const { return running_.load(); }

private:
    // Belongs to the model turn, not to whichever frame arrives while it thinks.
    struct PlannedFrame {
        uint64_t seq = 0;
        uint64_t geometry_generation = 0;
        int64_t stop_generation = 0;
        std::string jpeg;
        std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    };

    struct PendingReply {
        bool ready = false;
        bool cancelled = false;
        int64_t hold_generation = 0;
        std::string input_mode;
        double received_at = 0;
        uint64_t received_seq = 0;
        ecu::json::Value value;
    };

    struct Session {
        Socket ws_fd = invalid_socket;
        std::mutex write_mu;
        std::string session_id;
        std::string mode = "background";
        std::string configured_mode;
        // Negotiated once. A tool cannot turn a fixed session into an automatic one.
        bool automatic_input = false;
        std::string last_input = "background";
        std::string drive_channel;
        std::string status = "Listening";
        bool owner = false;
        std::string owner_proof;
        bool drive_consent = false;
        bool confirmations = true;
        int max_consecutive_refusals = ecu::planner::kMaxConsecutiveRefusals;
        std::string capture_mode = "screen";
#ifdef _WIN32
        std::string platform = "windows";
#else
        std::string platform = "macos";
#endif
        std::set<std::string> capabilities;
        std::string target_app;
        std::string frames_held;
        bool awaiting_fresh_frame = false;
        std::optional<uint32_t> last_frame_seq;
        int64_t hold_generation = 0;
        int64_t stop_generation = 0;
        bool action_busy = false;
        std::string input_owner;
        std::set<std::string> reported_held;
        std::string ax_focus_title;
        // 引导只能引用当前画面的标注表。它不能授权点击或替代 MCP 查询结果。
        std::string guide_table;
        uint64_t guide_frame_seq = 0;
        // A delayed internal query must never replace the table an MCP client is using.
        struct NativeBinding {
            std::string id;
            std::string display;
            int64_t hold_generation = -1;
            uint64_t query = 0;
            bool pending = false;
            std::chrono::steady_clock::time_point published{};
        };
        NativeBinding external_table, planner_table;
        bool native_busy_locked() const;
        void invalidate_tables_locked() { external_table = {}; planner_table = {}; }
        uint64_t ax_version = 0;
        std::string last_ax_table;
        int64_t last_ax_hold_gen = -1;
        std::vector<ecu::json::Value> last_ax_elements;
        ecu::json::Value last_ax_diff;
        ecu::safety::SafetyGate safety;
        int64_t next_task_id = 1;
        int64_t planner_task_id = 0;  // Bound to task_cancel under state_mu.
        // Private, single-use continuation. Never added to the MCP task store.
        struct Dialogue {
            std::string task, provider, mode;
            std::vector<std::pair<std::string, std::string>> turns;
            bool form_only = false;
        };
        std::optional<Dialogue> reply;
        std::vector<ecu::json::Value> tasks;
        // A stopped task never borrows the cancellation flag of its successor.
        std::shared_ptr<std::atomic_bool> task_cancel = std::make_shared<std::atomic_bool>(false);
        std::string pcm;
        bool audio_overflow = false;
        std::shared_ptr<std::atomic_bool> transcription;
        std::string memory_context;
#ifdef _WIN32
        std::string display_drive_revocation;
#endif
        std::unique_ptr<ecu::live::LiveController> live;
        std::atomic<bool> alive{true};

        // Serialize start/stop and their events, never long-running inference or waits.
        // Take this before state_mu whenever both locks are needed.
        std::recursive_mutex transition_mu;
        std::mutex state_mu;
        std::condition_variable state_cv;
        std::deque<FrameEntry> ring;  // newest at back(), bounded by kMaxRingFrames
        // Preserve mapping transitions even after the original frame leaves the ring.
        int geometry_width = 0;
        int geometry_height = 0;
        std::string geometry_display;
        std::atomic_uint64_t geometry_generation{0};
        std::atomic_bool geometry_pending{false};
        void note_geometry_locked(const FrameEntry& frame);
        std::map<uint64_t, std::pair<int, int>> meta_dims;  // seq -> (w, h)
        std::map<uint64_t, std::string> meta_display;       // seq -> display, scale and crop
        std::map<uint64_t, double> meta_captured;           // client clock, may precede encoding
        std::map<uint64_t, std::vector<int>> meta_changed_rect;  // seq -> [x, y, w, h]
        int64_t cmd_counter = 0;
        int64_t query_counter = 0;
        std::map<std::string, std::shared_ptr<PendingReply>> pending;
        struct VideoControl {
            std::string epoch;
            int64_t last_action = 0;
            bool busy = false;
            std::atomic_bool cancelled = false;
        };
        std::shared_ptr<VideoControl> video_control;
#ifdef _WIN32
        std::set<std::string> video_epochs;
#endif
        std::string active_channel;

        bool send_envelope(std::string_view type, ecu::json::Value data,
                           const std::function<bool()>& before_write = {});
        bool send_ws_json(const ecu::json::Value& msg, const std::function<bool()>& before_write = {});
        std::optional<ecu::json::Value> wait_reply(const std::string& id, int timeout_ms,
                                                   double* received_at = nullptr, uint64_t* received_seq = nullptr);
        void cancel_waits_locked();
        void cancel_audio_locked();
        void cancel_video_locked();
        bool allows_input_locked(const std::string& route) const;
        std::string default_input_locked(const std::string& channel) const;
        void describe_input_locked(ecu::json::Value& out) const;
        void reset_input_locked();
        // All privacy state and the frame ring share state_mu.
        bool privacy_blocked_locked() const { return !frames_held.empty() || awaiting_fresh_frame; }
        bool video_frame_compatible_locked(uint64_t expected) const;
        std::string privacy_reason_locked() const;
        void update_privacy_locked(const ecu::json::Value& state);
        void resume_if_ready_locked();
    };

    void ws_accept_loop();
    void unix_accept_loop();
    void handle_ws_client(Socket fd);
    void handle_unix_client(Control fd);
    void handle_ws_text(const std::shared_ptr<Session>& s, std::string_view text);
    void handle_video_control(const std::shared_ptr<Session>& s, std::string_view type,
                              const ecu::json::Value& data);
    void handle_ws_binary(const std::shared_ptr<Session>& s, std::string_view data);
    void end_audio(const std::shared_ptr<Session>& s);
    void accept_speech(const std::shared_ptr<Session>& s, const speech::Transcript& result);
    void stop_session(const std::shared_ptr<Session>& s);
    bool finish_control(const std::string& channel_id);
    void launch(std::function<void()> job, Socket fd = invalid_socket);

    ecu::json::Value dispatch_control(const ecu::json::Value& req,
                                      const std::string& channel_id,
                                      bool continuous,
                                      bool& keep_open);

    ecu::json::Value dispatch_lines(const std::shared_ptr<Session>& s,
                                    const std::vector<std::string>& lines,
                                    std::optional<uint64_t> expected_seq,
                                    const std::string& expected_table,
                                    const ecu::json::Value* timeline,
                                    int fps,
                                    int after_ms,
                                    int drag_hz,
                                    const std::string& intent,
                                    const std::string& client_label,
                                    const std::string& channel_id,
                                    bool continuous,
                                    bool& keep_open,
                                    bool is_step,
                                    std::string& error_out,
                                    const std::atomic_bool* cancelled = nullptr,
                                    std::optional<int64_t> planned_generation = std::nullopt,
                                    const std::string& requested_mode = {},
                                    bool require_confirmations = false,
                                    const std::string& video_epoch = {},
                                    bool wait_for_change = false,
                                    bool roi = false,
                                    const std::string& feedback_mode = {},
                                    const PlannedFrame* plan = nullptr,
                                    const planner::BrowserGuard* browser_guard = nullptr);

    ecu::json::Value run_native_query(const std::shared_ptr<Session>& s,
                                      const std::string& op,
                                      std::optional<int64_t> wid,
                                      int timeout_ms = 5000,
                                      const std::atomic_bool* planner_cancel = nullptr);

    std::optional<ecu::planner::FrameSnapshot> observe_snapshot(const std::shared_ptr<Session>& s,
                                                                bool wait_for_frame,
                                                                std::string& err_out,
                                                                const std::atomic_bool* cancelled = nullptr,
                                                                std::chrono::steady_clock::time_point deadline =
                                                                    std::chrono::steady_clock::time_point::max(),
                                                                double captured_after = -1,
                                                                std::optional<uint64_t> after_seq = std::nullopt,
                                                                PlannedFrame* plan = nullptr);

    int64_t start_task_on_session(const std::shared_ptr<Session>& s,
                                  const std::string& text,
                                  const std::string& provider_override,
                                  const std::string& mode_override,
                                  const std::string& origin,
                                  int max_turns = 0,
                                  int max_seconds = 0,
                                  int max_consecutive_refusals = 0,
                                  bool local_input = false,
                                  const std::string& reply_to = {});

    void stop_active_tasks(const std::shared_ptr<Session>& s, const std::string& state = "stopped");
    void emit_task_updated(const std::shared_ptr<Session>& s, const ecu::json::Value& task,
                           const std::string& reply_kind = {});

    std::string next_cmd_id(Session& s);
    std::string verify_owner_proof(ecu::json::Value& data);
    void write_endpoint_marker();
    void remove_endpoint_marker();

    HubConfig cfg_;
    std::string socket_path_;
    std::string marker_path_;
    std::string marker_value_;

    std::atomic<bool> running_{false};
    std::atomic<int> bound_port_{0};
    Socket ws_listen_fd_ = invalid_socket;
    Control unix_listen_fd_ = -1;
#ifdef _WIN32
    void* pipe_stop_ = nullptr;
#endif

    std::thread ws_thread_;
    std::thread unix_thread_;
    std::mutex workers_mu_;
    std::vector<std::future<void>> workers_;
    std::set<Socket> client_fds_;

    std::mutex mu_;
    std::set<std::string> used_nonces_;
    std::shared_ptr<Session> active_session_;
    std::atomic<uint64_t> channel_seq_{1};
};

}  // namespace ecu::hub
