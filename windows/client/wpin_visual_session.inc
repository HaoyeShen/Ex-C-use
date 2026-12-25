    struct VisualControlWake {
        std::mutex mutex;
        std::condition_variable changed;
        bool pending = false;

        void signal() {
            std::lock_guard lock(mutex);
            pending = true;
            changed.notify_one();
        }

        bool wait(const std::atomic_bool& running) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return pending || !running.load(); });
            pending = false;
            return running.load();
        }
    };

    std::shared_ptr<VisualControlWake> visual_control_wake = std::make_shared<VisualControlWake>();
    std::atomic_bool visual_frame_ready{false};
    VisualMedia visual_media{
        [wake = visual_control_wake] { wake->signal(); },
        [this] {
            std::lock_guard lock(capture_wait_mu);
            visual_frame_ready.store(true);
            capture_wake.notify_one();
        }};
    std::thread visual_control_thread;
    std::condition_variable visual_changed;
    std::string visual_epoch, visual_worker_epoch, visual_note;
    bool visual_begin_sent = false;
    bool visual_transport_held = false;
    bool visual_ready = false;
    ULONGLONG visual_begin_at = 0;
    uint64_t visual_verified = 0;
    uint64_t visual_action_serial = 0, visual_pending_id = 0;
    uint64_t visual_pending_seq = 0;
    bool visual_forwarded = false;
    std::optional<ecu::json::Value> visual_result;
    std::deque<std::string> visual_hub_replies;
    ecu::planner::FrameSnapshot visual_latest;
    double visual_latest_at = 0;
    std::atomic_bool visual_cancel{true};
    std::atomic_bool visual_task_running{false};
    std::thread visual_task;
    std::string visual_reply_id, visual_reply_context, visual_reply_provider;
    uint64_t visual_task_serial = 0;

    void invalidate_visual_locked(std::string reason = {}) {
        visual_epoch.clear();
        visual_ready = false;
        visual_latest = {};
        visual_latest_at = 0;
        visual_pending_id = 0;
        visual_hub_replies.clear();
        visual_result.reset();
        visual_reply_id.clear();
        visual_reply_context.clear();
        visual_cancel.store(true);
        if (!reason.empty()) visual_note = std::move(reason);
        visual_changed.notify_all();
    }

    bool update_transport_hold(bool on) {
        auto state = ecu::json::Value::object();
        state["frames_held"] = on ? ecu::json::Value("video_transport_transition") : ecu::json::Value();
        if (on) state["drive_consent"] = false;
        if (!send_env("client.state", std::move(state))) return false;
        visual_transport_held = on;
        return true;
    }

    void on_video_result(const ecu::json::Value& data) {
        const auto* epoch = data.get("session_epoch");
        const auto* id = data.get("id");
        if (!epoch || !epoch->is_string() || !id || !id->is_int()) return;
        std::lock_guard lock(mu);
        if (visual_epoch.empty() || epoch->as_string() != visual_epoch ||
            (id->as_int() != 0 && (id->as_int() < 1 || static_cast<uint64_t>(id->as_int()) != visual_pending_id))) return;
        if (visual_hub_replies.size() >= 8) return;
        auto reply = data;
        reply["type"] = "result";
        visual_hub_replies.push_back(ecu::json::dump(reply));
        visual_control_wake->signal();
    }

    void pump_visual_control() {
        std::deque<std::string> hub_replies;
        std::string reply_epoch;
        {
            std::lock_guard lock(mu);
            if (visual_epoch.empty()) return;
            reply_epoch = visual_epoch;
            hub_replies.swap(visual_hub_replies);
        }
        for (const auto& message : hub_replies) {
            if (!visual_media.send_from_sender(message)) {
                std::lock_guard lock(mu);
                if (visual_epoch == reply_epoch)
                    invalidate_visual_locked("实时控制回执未确认，已停止该会话。");
                return;
            }
        }

        while (const auto wire = visual_media.poll_at_receiver()) {
            const auto item = ecu::json::parse(*wire);
            if (!item || !item->is_object()) continue;
            const auto* label = item->get("type");
            const auto* epoch = item->get("session_epoch");
            const auto* id = item->get("id");
            const auto* ok = item->get("ok");
            std::lock_guard lock(mu);
            if (!label || label->as_string_or("") != "result" || !epoch ||
                epoch->as_string_or("") != visual_epoch || visual_epoch.empty() || !id || !id->is_int() ||
                !ok || !ok->is_bool()) continue;
            if (id->as_int() == 0) {
                if (ok->as_bool()) { visual_ready = true; visual_note = "实时视觉控制已就绪。"; }
                else invalidate_visual_locked("Hub 拒绝了实时控制，请确认后台共享已就绪。");
            } else if (id->as_int() > 0 && static_cast<uint64_t>(id->as_int()) == visual_pending_id && visual_forwarded) {
                visual_result = *item;
            }
            visual_changed.notify_all();
        }

        while (const auto wire = visual_media.poll_at_sender()) {
            const auto item = ecu::json::parse(*wire);
            if (!item || !item->is_object()) continue;
            const auto* label = item->get("type");
            const auto* epoch = item->get("session_epoch");
            const auto* id = item->get("id");
            const auto* seq = item->get("expected_seq");
            const auto* lines = item->get("lines");
            if (!label || label->as_string_or("") != "action" || !epoch || !epoch->is_string() ||
                !id || !id->is_int() || id->as_int() < 1 || !seq || !seq->is_int() || seq->as_int() < 1 ||
                !lines || !lines->is_array() || lines->as_array().size() != 1 ||
                !lines->as_array()[0].is_string()) continue;
            std::lock_guard lock(mu);
            if (!visual_ready || paused.load() || !hold_reason.empty() || visual_epoch != epoch->as_string() ||
                static_cast<uint64_t>(id->as_int()) != visual_pending_id ||
                static_cast<uint64_t>(seq->as_int()) != visual_pending_seq || visual_forwarded) continue;
            const auto known = std::find_if(sent_frames.begin(), sent_frames.end(), [&](const FrameMapping& f) {
                return f.seq == visual_pending_seq && steady_s() - f.captured_at < 4.0;
            });
            if (known == sent_frames.end()) {
                visual_forwarded = true;
                auto error = *item;
                error["type"] = "result";
                error["ok"] = false;
                error["status"] = "stale_frame";
                if (!visual_media.send_from_sender(ecu::json::dump(error))) {
                    invalidate_visual_locked("实时控制回执未确认，已停止该会话。");
                    return;
                }
                continue;
            }
            visual_forwarded = true;
            if (!send_env("video.control.action", *item)) {
                invalidate_visual_locked("实时控制连接已断开。");
                break;
            }
        }
    }

    std::string prepare_visual_transport() {
        std::string desired;
        {
            std::lock_guard lock(mu);
            if (!running.load() || !connected.load() || paused.load()) {
                if (!visual_epoch.empty()) invalidate_visual_locked();
            }
            desired = visual_epoch;
        }
        if (desired != visual_worker_epoch) {
            visual_begin_sent = false;
            visual_media.stop();
            if (connected.load() && !paused.load() && !update_transport_hold(true)) {
                std::lock_guard lock(mu);
                invalidate_visual_locked("无法更新本机共享状态。");
                return {};
            }
            visual_worker_epoch = desired;
            if (!desired.empty()) {
                visual_media.start(desired);
                visual_begin_at = GetTickCount64();
            }
        }
        return desired;
    }

    void service_visual(const std::string& desired) {
        if (desired.empty()) return;
        if (std::string error = visual_media.take_error(); !error.empty()) {
            std::lock_guard lock(mu);
            if (visual_epoch == desired) invalidate_visual_locked(std::move(error));
            return;
        }

        if (auto frame = visual_media.poll_frame()) {
            float quality = 0;
            {
                std::lock_guard lock(mu);
                if (visual_epoch != desired || paused.load() || !hold_reason.empty() ||
                    !target_is_available() || steady_s() - frame->captured_s > 0.8) return;
                quality = cfg.jpeg_quality;
            }
            frame->jpeg = encode_bgra_jpeg(frame->bgra.data(), frame->width, frame->height, quality);
            if (frame->jpeg.empty()) return;
            {
                std::lock_guard lock(mu);
                if (visual_epoch != desired || paused.load() || !hold_reason.empty() || !target_is_available()) return;
            }
            if (visual_transport_held && !update_transport_hold(false)) return;
            if (!send_captured_frame(*frame)) return;

            if (!visual_begin_sent) {
                auto begin = ecu::json::Value::object();
                begin["session_epoch"] = desired;
                visual_begin_sent = send_env("video.control.begin", std::move(begin));
            }
            auto encoded = ecu::fast::base64_encode(frame->jpeg.data(), frame->jpeg.size());
            std::lock_guard lock(mu);
            if (visual_epoch == desired) {
                visual_latest = {frame->seq, frame->width, frame->height, std::move(encoded), target_app,
                                 frame->changed, 0, "background", true, {}, {}, {}, false};
                visual_latest_at = frame->captured_s;
                ++visual_verified;
                visual_changed.notify_all();
            }
        }
        std::lock_guard lock(mu);
        if (visual_epoch == desired && !visual_ready && GetTickCount64() - visual_begin_at > 5500)
            invalidate_visual_locked("未取得可验证的 WebRTC 画面或 Hub 就绪回执。");
    }

    std::optional<ecu::planner::FrameSnapshot> observe_visual(uint64_t after, std::string_view epoch) {
        std::unique_lock lock(mu);
        bool available = visual_changed.wait_for(lock, std::chrono::seconds(4), [&] {
            return visual_cancel.load() || !connected.load() || paused.load() || visual_epoch != epoch ||
                (visual_ready && visual_latest.seq > after && steady_s() - visual_latest_at < 0.7);
        });
        if (!available || visual_cancel.load() || !connected.load() || paused.load() || !target_is_available() ||
            visual_epoch != epoch) return {};
        return visual_latest;
    }

    bool send_visual_action(std::string_view line, uint64_t seq, std::string_view epoch, std::string& detail) {
        std::unique_lock lock(mu);
        if (!visual_ready || visual_epoch != epoch || paused.load() || !hold_reason.empty() ||
            !target_is_available() || visual_pending_id) {
            detail = "stale_session";
            return false;
        }
        const auto id = ++visual_action_serial;
        visual_pending_id = id;
        visual_pending_seq = seq;
        visual_forwarded = false;
        visual_result.reset();
        auto action = ecu::json::Value::object();
        action["type"] = "action";
        action["session_epoch"] = std::string(epoch);
        action["id"] = static_cast<int64_t>(id);
        action["expected_seq"] = static_cast<int64_t>(seq);
        action["lines"] = ecu::json::Value::Array{std::string(line)};
        if (!visual_media.send_from_receiver(ecu::json::dump(action))) {
            visual_pending_id = 0;
            detail = "data_channel_closed";
            return false;
        }
        const bool received = visual_changed.wait_for(lock, std::chrono::seconds(65), [&] {
            return visual_cancel.load() || visual_epoch != epoch || visual_result.has_value();
        });
        bool ok = false;
        if (received && visual_result && visual_epoch == epoch && !visual_cancel.load()) {
            const auto* flag = visual_result->get("ok");
            const auto* why = visual_result->get("status");
            ok = flag && flag->as_bool();
            detail = why ? why->as_string_or("") : "";
        } else detail = "interrupted";
        visual_pending_id = 0;
        visual_result.reset();
        return ok;
    }

    static std::optional<std::string> visual_action_line(const ecu::commands::ParsedCommand& command,
                                                         int width, int height) {
        const auto argument = [&](const char* key) {
            const auto* value = command.args.get(key);
            return value && value->is_int() ? std::optional<int64_t>(value->as_int()) : std::nullopt;
        };
        const auto point = [&](const char* x_key, const char* y_key) -> std::optional<std::string> {
            const auto x = argument(x_key), y = argument(y_key);
            if (!x || !y || *x < 0 || *x >= width || *y < 0 || *y >= height) return std::nullopt;
            return std::to_string(*x) + " " + std::to_string(*y);
        };
        if (command.verb == "drag") {
            const auto start = point("x1", "y1"), end = point("x2", "y2");
            if (!start || !end) return std::nullopt;
            return "drag " + *start + " " + *end;
        }
        const auto position = point("x", "y");
        if (!position) return std::nullopt;
        if (command.verb == "scroll") {
            const auto dx = argument("dx"), dy = argument("dy");
            if (!dx || !dy || *dx < -1200 || *dx > 1200 || *dy < -1200 || *dy > 1200) return std::nullopt;
            return "scroll " + *position + " " + std::to_string(*dx) + " " + std::to_string(*dy);
        }
        if (command.verb == "click" || command.verb == "double" || command.verb == "move")
            return command.verb + " " + *position;
        return std::nullopt;
    }

    void run_visual_task(std::string id, std::string text, std::string spec, std::string epoch) {
        const auto emit = [&](const std::string& state, const std::string& result) {
            if (owner->on_task_update) owner->on_task_update(id, state, result.empty() ? text : text + "\n" + result);
        };
        const auto finish = [&](const char* state, const std::string& result) {
            emit(state, result);
            visual_task_running.store(false);
        };
        emit("active", "");
        try {
            const auto provider = ecu::planner::resolve_provider(spec);
            auto turns = ecu::json::Value::array();
            turns.as_array().push_back(ecu::json::Value::Object{{"role", "user"}, {"content", text}});
            uint64_t observed = 0;
            for (int step = 0; step < 12 && !visual_cancel.load(); ++step) {
                const auto frame = observe_visual(observed, epoch);
                if (!frame) return finish("stopped", "安全的视频画面已失效。");
                observed = frame->seq;
                const auto dimensions = std::to_string(frame->width) + "×" + std::to_string(frame->height);
                const std::string prompt =
                    "你只能观察当前已授权的单个窗口，只能根据截图返回一行。图像尺寸 " + dimensions +
                    "，左上角 (0,0)。动作使用绝对像素整数。允许 click X Y、double X Y、move X Y、"
                    "scroll X Y DX DY、drag X1 Y1 X2 Y2。滚动量限制在 -1200 到 1200。"
                    "等待新画面返回 observe；核对目标已达到后返回 done \"结果\"；需用户回答时返回 note \"问题\"。"
                    "每次只提出一个动作，禁止依据旧画面推测。";
                std::string line;
                bool extra = false;
                const auto error = ecu::planner::stream_model_turn(provider, prompt, turns, *frame,
                    [&](const std::string& answer) {
                        if (line.empty()) { line = answer; return true; }
                        extra = true;
                        return false;
                    }, visual_cancel);
                if (visual_cancel.load()) return finish("stopped", "实时视觉任务已停止。");
                if (!error.empty()) return finish("failed", error);
                const auto parsed = ecu::commands::parse_line(line);
                const auto* cmd = parsed ? std::get_if<ecu::commands::ParsedCommand>(&*parsed) : nullptr;
                if (!extra && line == "observe") continue;
                if (extra || !cmd) return finish("failed", "模型没有返回单条有效指令。");
                if (cmd->verb == "done" || cmd->verb == "note") {
                    const auto* value = cmd->args.get("text");
                    const auto response = value ? value->as_string_or("") : "";
                    if (cmd->verb == "note" && !response.empty()) {
                        {
                            std::lock_guard lock(mu);
                            if (visual_epoch == epoch) {
                                visual_reply_id = id;
                                visual_reply_context = text + "\n模型提问：" + response;
                                visual_reply_provider = spec;
                            }
                        }
                        finish("done", response);
                        if (owner->on_model_question) owner->on_model_question(id, response);
                        return;
                    }
                    return finish("done", response);
                }
                const auto action = visual_action_line(*cmd, frame->width, frame->height);
                if (!action) return finish("failed", "模型请求的动作或坐标超出授权范围。");
                std::string detail;
                const bool executed = send_visual_action(*action, observed, epoch, detail);
                if (!executed && detail != "stale_frame") return finish("failed", "实时动作未得到确认：" + detail);
                turns.as_array().push_back(ecu::json::Value::Object{{"role", "assistant"}, {"content", *action}});
                turns.as_array().push_back(ecu::json::Value::Object{{"role", "user"},
                    {"content", executed ? "已收到动作回执，请在下一张画面核对结果。" : "画面已失效，未执行。请根据新画面判断。"}});
            }
            finish(visual_cancel.load() ? "stopped" : "failed",
                   visual_cancel.load() ? "实时视觉任务已停止。" : "已达到实时视觉任务步数上限。");
        } catch (...) {
            finish("failed", "实时视觉任务未能继续。");
        }
    }
