#include "ecu_live.hpp"
#include "ecu_fast.hpp"
#include "ecu_speech.hpp"
#include "ecu_win.hpp"
#include "ecu_win_http.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <thread>

namespace ecu::live {
namespace {
using Value = json::Value;
using Object = Value::Object;
using Array = Value::Array;

struct Setup {
    std::string url;
    win::Headers headers;
    Value message;
    bool gemini = false;
};

Setup setup(const std::string& vendor, std::string model, bool speak) {
    Setup s;
    s.gemini = vendor == "gemini" || vendor == "gemini-live" || vendor == "google";
    bool qwen = vendor == "qwen" || vendor == "qwen-realtime";
    if (!s.gemini && !qwen && vendor != "openai" && vendor != "openai-realtime")
        throw std::invalid_argument("不支持的实时协作模型。");
    if (model.starts_with("models/")) model.erase(0, 7);
    if (model.size() > 128 || model.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._") != model.npos)
        throw std::invalid_argument("实时模型名称无效。");
    auto key = win::environment(s.gemini ? "GEMINI_API_KEY" : qwen ? "DASHSCOPE_API_KEY" : "OPENAI_API_KEY");
    if (s.gemini && key.empty()) key = win::environment("GOOGLE_API_KEY");
    if (key.empty()) throw std::invalid_argument("未配置实时协作模型密钥。");
    auto base = win::environment(s.gemini ? "GEMINI_BASE_URL" : qwen ? "DASHSCOPE_BASE_URL" : "OPENAI_BASE_URL");
    while (base.ends_with('/')) base.pop_back();
    if (base.starts_with("wss://")) base.replace(0, 6, "https://");
    if (base.starts_with("ws://")) base.replace(0, 5, "http://");
    if (base.find('?') != base.npos) throw std::invalid_argument("实时服务地址无效。");
    const char* prompt = "你是 Ex C-use 的 Windows 语音与画面助手。用中文简短回答，只讨论用户授权的窗口。";
    if (s.gemini) {
        if (base.empty()) base = "https://generativelanguage.googleapis.com";
        if (model.empty()) model = "gemini-2.5-flash-native-audio-preview";
        s.url = base + "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
        s.headers["x-goog-api-key"] = key;
        s.message = Object{{"setup", Object{
            {"model", "models/" + model},
            {"generationConfig", Object{{"responseModalities", Array{speak ? "AUDIO" : "TEXT"}}}},
            {"systemInstruction", Object{{"parts", Array{Object{{"text", prompt}}}}}}
        }}};
    } else {
        if (base.empty()) base = qwen ? "https://dashscope.aliyuncs.com/api-ws/v1/realtime" : "https://api.openai.com/v1";
        if (model.empty()) model = qwen ? "qwen-omni-turbo-realtime" : "gpt-realtime";
        s.url = base + (base.ends_with("/realtime") ? "" : "/realtime") + "?model=" + model;
        s.headers["Authorization"] = "Bearer " + key;
        if (!qwen) s.headers["OpenAI-Beta"] = "realtime=v1";
        Array modes{"text"};
        if (speak) modes.emplace_back("audio");
        s.message = Object{{"type", "session.update"}, {"session", Object{
            {"instructions", prompt}, {"modalities", modes}, {"input_audio_format", "pcm16"}
        }}};
    }
    return s;
}

std::string packet(bool gemini, bool image, const uint8_t* bytes, size_t length) {
    std::vector<uint8_t> pcm;
    if (gemini && !image) {
        const auto wave = speech::resample({reinterpret_cast<const char*>(bytes), length}, speech::microphone_rate);
        pcm.reserve(wave.size() * 2);
        for (float v : wave) {
            auto sample = static_cast<int16_t>(std::clamp(std::lround(v * 32768), -32768L, 32767L));
            pcm.push_back(static_cast<uint8_t>(sample));
            pcm.push_back(static_cast<uint8_t>(static_cast<uint16_t>(sample) >> 8));
        }
        bytes = pcm.data();
        length = pcm.size();
    }
    auto b64 = fast::base64_encode(bytes, length);
    if (gemini) {
        const char* mime = image ? "image/jpeg" : "audio/pcm;rate=16000";
        Array chunks{Object{{"mimeType", mime}, {"data", std::move(b64)}}};
        return json::dump(Object{{"realtimeInput", Object{{"mediaChunks", std::move(chunks)}}}});
    }
    if (!image) return json::dump(Object{{"type", "input_audio_buffer.append"}, {"audio", std::move(b64)}});
    Array content{Object{{"type", "input_image"}, {"image_url", "data:image/jpeg;base64," + b64}}};
    return json::dump(Object{{"type", "conversation.item.create"}, {"item", Object{
        {"type", "message"}, {"role", "user"}, {"content", std::move(content)}
    }}});
}
}  // namespace

struct LiveController::Impl {
    std::recursive_mutex lifecycle;
    std::thread worker;
    std::atomic_bool cancel{false};
    bool gemini = false, fake = false;
    ULONGLONG last_image = 0;
    std::deque<std::string> outbox;
    size_t queued = 0;
};
LiveController::LiveController(LiveCallbacks cb) : impl_(std::make_unique<Impl>()), cb_(std::move(cb)) {}
LiveController::~LiveController() { stop(false); }
std::string LiveController::active_provider() const {
    std::lock_guard lock(mu_);
    return provider_;
}

void LiveController::start(const std::string& provider_spec, bool speak) {
    std::lock_guard transition(impl_->lifecycle);
    stop(false);
    if (!cb_.privacy_held || cb_.privacy_held()) {
        stop(true, "无法核实共享窗口的隐私状态，已拒绝实时协作。");
        return;
    }
    const auto spec = provider_spec.empty() ? "gemini-live:gemini-2.5-flash-native-audio-preview" : provider_spec;
    const auto split = spec.find(':');
    const auto vendor = spec.substr(0, split);
    const auto model = split == spec.npos ? "" : spec.substr(split + 1);
    uint64_t gen;
    {
        std::lock_guard lock(mu_);
        gen = ++generation_;
        provider_ = spec;
        speak_ = speak;
        impl_->last_image = 0;
        impl_->fake = vendor == "fake";
        impl_->cancel = false;
    }
    auto ready = [this, spec, gen] {
        if (impl_->cancel || cb_.privacy_held()) throw std::runtime_error("隐私保护已暂停共享。");
        double fps;
        {
            std::lock_guard lock(mu_);
            if (gen != generation_) return;
            active_ = true;
            fps = impl_->fake ? 2.0 : impl_->gemini ? 1.0 : 0.5;
        }
        if (cb_.emit) cb_.emit("live.state", Object{{"on", true}, {"provider", spec}, {"fps", fps},
                                                   {"audio_rate", 24000}, {"audio_kind", 4}});
    };
    try {
        if (vendor == "fake") {
            ready();
            if (cb_.emit) cb_.emit("live.transcript", Object{{"role", "agent"}, {"final", true},
                                                            {"text", "实时协作已就绪（本地测试模式）。"}});
            return;
        }
        auto remote = setup(vendor, model, speak);
        {
            std::lock_guard lock(mu_);
            impl_->gemini = remote.gemini;
        }
        impl_->worker = std::thread([this, gen, remote = std::move(remote), ready] {
            try {
                win::live_loop(remote.url, remote.headers, json::dump(remote.message), impl_->cancel, ready,
                    [this, gen] {
                        if (cb_.privacy_held()) throw std::runtime_error("隐私保护已暂停共享。");
                        std::lock_guard lock(mu_);
                        if (gen != generation_ || impl_->outbox.empty()) return std::string{};
                        auto data = std::move(impl_->outbox.front());
                        impl_->outbox.pop_front();
                        impl_->queued -= data.size();
                        return data;
                    },
                    [this, gen](const std::string& msg) { handle_remote_text(gen, msg); });
            } catch (...) { /* 远端响应可能包含隐私信息，不回显。 */ }
            {
                std::lock_guard lock(mu_);
                if (gen != generation_ || impl_->cancel) return;
                active_ = false;
                provider_.clear();
                impl_->outbox.clear();
                impl_->queued = 0;
            }
            if (cb_.emit) cb_.emit("live.state", Object{{"on", false}, {"error", "实时协作已断开或因隐私保护暂停。"}});
        });
    } catch (...) { stop(true, "无法启动实时协作，请检查模型、凭据与共享状态。"); }
}

void LiveController::stop(bool notify, const std::string& reason) {
    std::lock_guard transition(impl_->lifecycle);
    bool had_session;
    {
        std::lock_guard lock(mu_);
        ++generation_;
        impl_->cancel = true;
        had_session = !provider_.empty();
        active_ = false;
        provider_.clear();
        impl_->outbox.clear();
        impl_->queued = 0;
    }
    if (impl_->worker.joinable()) impl_->worker.join();
    if (notify && (had_session || !reason.empty()) && cb_.emit) {
        auto data = Value::object();
        data["on"] = false;
        if (!reason.empty()) data["error"] = reason;
        cb_.emit("live.state", data);
    }
}

void LiveController::push_media(uint8_t kind, const uint8_t* bytes, size_t len) {
    if (!active_ || !bytes || !len || (kind != 1 && kind != 4) || (kind == 4 && ((len & 1) || len > 96000)) ||
        len > 8 * 1024 * 1024 || !cb_.privacy_held || cb_.privacy_held()) return;
    bool gemini;
    uint64_t gen;
    {
        std::lock_guard lock(mu_);
        if (!active_ || impl_->fake) return;
        gen = generation_;
        gemini = impl_->gemini;
        if (kind == 1) {
            auto now = GetTickCount64();
            if (impl_->last_image && now - impl_->last_image < (gemini ? 1000ULL : 2000ULL)) return;
            impl_->last_image = now;
        }
    }
    auto message = packet(gemini, kind == 1, bytes, len);
    std::lock_guard lock(mu_);
    if (!active_ || generation_ != gen || impl_->outbox.size() >= 64 ||
        impl_->queued + message.size() > 12 * 1024 * 1024) return;
    impl_->queued += message.size();
    impl_->outbox.push_back(std::move(message));
}

void LiveController::handle_remote_text(uint64_t gen, const std::string& message) {
    { std::lock_guard lock(mu_); if (!active_ || gen != generation_) return; }
    if (!cb_.emit || cb_.privacy_held()) return;
    auto doc = json::parse(message);
    if (!doc || !doc->is_object()) return;
    auto transcript = [&](const Value* text, bool done, bool user = false) {
        if (text && text->is_string() && !text->as_string().empty())
            cb_.emit("live.transcript", Object{{"role", user ? "user" : "agent"}, {"final", done}, {"text", *text}});
    };
    auto type = doc->get("type");
    const std::string event = type ? type->as_string_or("") : "";
    if (event == "error" || doc->contains("error")) throw std::runtime_error("实时协作服务出错。");
    if (event == "response.text.delta" || event == "response.audio_transcript.delta" ||
        event == "response.output_text.delta" || event == "response.output_audio_transcript.delta")
        transcript(doc->get("delta"), false);
    else if (event == "response.text.done" || event == "response.audio_transcript.done" ||
             event == "response.output_text.done" || event == "response.output_audio_transcript.done")
        transcript(doc->get("text") ? doc->get("text") : doc->get("transcript"), true);
    else if (event == "input_audio_buffer.speech_started" || event == "input_audio_buffer.speech_stopped")
        cb_.emit("live.activity", Object{{"who", "user"}, {"active", event.ends_with("started")}});
    if (auto content = doc->get("serverContent")) {
        if (auto input = content->get("inputTranscription")) transcript(input->get("text"), false, true);
        if (auto turn = content->get("modelTurn")) {
            const auto parts = turn->get("parts");
            const auto complete = content->get("turnComplete");
            if (parts && parts->is_array()) for (const auto& part : parts->as_array()) {
                transcript(part.get("text"), complete && complete->as_bool());
                if (part.contains("inlineData")) cb_.emit("live.activity", Object{{"who", "agent"}, {"active", true}});
            }
        }
    }
}
}  // namespace ecu::live
