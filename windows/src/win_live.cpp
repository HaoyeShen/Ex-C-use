#include "ecu_live.hpp"
#include "ecu_fast.hpp"
#include "ecu_speech.hpp"
#include "ecu_win.hpp"
#include "ecu_win_http.hpp"
#include "win_live_duplex.hpp"

#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <thread>

namespace ecu::live {
namespace {
using Value = json::Value;
using Object = Value::Object;
using Array = Value::Array;

enum class Protocol { realtime, gemini, duplex };

struct Setup {
    std::string url;
    win::Headers headers;
    Value message;
    Protocol protocol = Protocol::realtime;
};

Setup setup(const std::string& vendor, std::string model, bool speak) {
    Setup s;
    const bool gemini = vendor == "gemini" || vendor == "gemini-live" || vendor == "gemini-duplex" || vendor == "google";
    bool qwen = vendor == "qwen" || vendor == "qwen-realtime";
    if (!gemini && !qwen && vendor != "openai" && vendor != "openai-realtime" && vendor != "realtime")
        throw std::invalid_argument("不支持的实时协作模型。");
    if (model.starts_with("models/")) model.erase(0, 7);
    if (model.size() > 128 || model.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._") != model.npos)
        throw std::invalid_argument("实时模型名称无效。");
    auto key = win::environment(gemini ? "GEMINI_API_KEY" : qwen ? "DASHSCOPE_API_KEY" : "OPENAI_API_KEY");
    if (gemini && key.empty()) key = win::environment("GOOGLE_API_KEY");
    if (key.empty()) throw std::invalid_argument("未配置实时协作模型密钥。");
    auto base = win::environment(gemini ? "GEMINI_BASE_URL" : qwen ? "DASHSCOPE_BASE_URL" : "OPENAI_BASE_URL");
    while (base.ends_with('/')) base.pop_back();
    if (base.starts_with("wss://")) base.replace(0, 6, "https://");
    if (base.starts_with("ws://")) base.replace(0, 5, "http://");
    if (base.find('?') != base.npos) throw std::invalid_argument("实时服务地址无效。");
    const char* prompt = "你是 Wingpin 的 Windows 语音与画面助手。用中文简短回答，只讨论用户授权的窗口。";
    if (gemini) {
        if (base.empty()) base = "https://generativelanguage.googleapis.com";
        s.headers["x-goog-api-key"] = key;
        if (model == duplex::model_name || (vendor == "gemini-duplex" && model.empty())) {
            s.protocol = Protocol::duplex;
            s.url = std::move(base);
            s.url += duplex::endpoint;
            s.message = duplex::create(duplex::model_name, prompt);
            return s;
        }
        s.protocol = Protocol::gemini;
        if (model.empty()) model = "gemini-live-1";
        s.url = base + "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
        Object config{{"model", "models/" + model},
                      {"generationConfig", Object{{"responseModalities", Array{"AUDIO"}}}},
                      {"systemInstruction", Object{{"parts", Array{Object{{"text", prompt}}}}}},
                      {"inputAudioTranscription", Object{}}, {"outputAudioTranscription", Object{}}};
        s.message = Object{{"setup", std::move(config)}};
    } else {
        if (base.empty()) base = qwen ? "https://dashscope.aliyuncs.com/api-ws/v1/realtime" : "https://api.openai.com/v1";
        if (model.empty()) model = qwen ? "qwen-omni-turbo-realtime" : "gpt-realtime";
        s.url = base + (base.ends_with("/realtime") ? "" : "/realtime") + "?model=" + model;
        s.headers["Authorization"] = "Bearer " + key;
        if (qwen) {
            Array modes{"text"};
            if (speak) modes.emplace_back("audio");
            s.message = Object{{"type", "session.update"}, {"session", Object{
                {"instructions", prompt}, {"modalities", modes}, {"input_audio_format", "pcm16"},
                {"output_audio_format", "pcm16"}
            }}};
        } else {
            const Object pcm{{"type", "audio/pcm"}, {"rate", 24000}};
            s.message = Object{{"type", "session.update"}, {"session", Object{
                {"type", "realtime"}, {"instructions", prompt}, {"output_modalities", Array{speak ? "audio" : "text"}},
                {"audio", Object{{"input", Object{{"format", pcm}, {"turn_detection", Object{{"type", "server_vad"}}}}},
                                 {"output", Object{{"format", pcm}}}}}
            }}};
        }
    }
    return s;
}

std::string packet(Protocol protocol, bool image, const uint8_t* bytes, size_t length) {
    std::vector<uint8_t> pcm;
    if (protocol != Protocol::realtime && !image) {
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
    if (protocol == Protocol::duplex) return duplex::media(image, std::move(b64));
    if (protocol == Protocol::gemini) {
        const char* mime = image ? "image/jpeg" : "audio/pcm;rate=16000";
        return json::dump(Object{{"realtimeInput", Object{
            {image ? "video" : "audio", Object{{"mimeType", mime}, {"data", std::move(b64)}}}
        }}});
    }
    if (!image) return json::dump(Object{{"type", "input_audio_buffer.append"}, {"audio", std::move(b64)}});
    Array content{Object{{"type", "input_image"}, {"image_url", "data:image/jpeg;base64," + b64}}};
    return json::dump(Object{{"type", "conversation.item.create"}, {"item", Object{
        {"type", "message"}, {"role", "user"}, {"content", std::move(content)}
    }}});
}
std::vector<uint8_t> voice_pcm(const Value* encoded) {
    if (!encoded || !encoded->is_string()) return {};
    const auto& text = encoded->as_string();
    if (text.empty() || text.size() > 131072) return {};
    DWORD length = 0;
    constexpr DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
    if (!CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()), flags,
                              nullptr, &length, nullptr, nullptr) || !length || (length & 1)) return {};
    std::vector<uint8_t> bytes(length);
    if (!CryptStringToBinaryA(text.data(), static_cast<DWORD>(text.size()), flags,
                              bytes.data(), &length, nullptr, nullptr)) return {};
    bytes.resize(length);
    return bytes;
}
}  // namespace

struct LiveController::Impl {
    LiveCallbacks cb;
    mutable std::mutex mu;
    std::recursive_mutex lifecycle;
    std::thread worker;
    std::atomic_bool cancel{false};
    std::atomic_bool active{false};
    uint64_t generation = 0;
    std::string provider;
    std::string live_id;
    bool speak = false;
    Protocol protocol = Protocol::realtime;
    bool fake = false;
    ULONGLONG last_image = 0;
    struct Media { std::string payload; ULONGLONG queued_at; bool audio; };
    std::deque<Media> outbox;
    size_t queued = 0;

    explicit Impl(LiveCallbacks callbacks) : cb(std::move(callbacks)) {}

    void handle_remote_text(uint64_t gen, const Value& doc, duplex::Transcripts* duplex_transcripts) {
        bool audio = false;
        Protocol from;
        std::string id;
        {
            std::lock_guard lock(mu);
            if (!active.load() || gen != generation) return;
            audio = speak;
            from = protocol;
            id = live_id;
        }
        if (!cb.emit || cb.privacy_held()) return;
        const auto emit = [&](const char* event, Object object) {
            if (!id.empty()) object["live_id"] = id;
            cb.emit(event, object);
        };
        const auto transcript = [&](const Value* text, bool done, bool user = false) {
            if (text && text->is_string() && !text->as_string().empty())
                emit("live.transcript", Object{{"role", user ? "user" : "agent"}, {"final", done}, {"text", *text}});
        };
        const auto voice = [&](const Value* packet) {
            if (!audio || !cb.voice || cb.privacy_held()) return;
            const auto bytes = voice_pcm(packet);
            if (!bytes.empty() && !cb.privacy_held()) cb.voice(bytes.data(), bytes.size());
        };
        if (duplex_transcripts) {
            voice(duplex::audio_data(doc));
            if (auto result = duplex_transcripts->update(doc)) {
                const Value text(std::move(result->text));
                transcript(&text, true, result->user);
            }
            return;
        }
        const auto type = doc.get("type");
        const std::string event = type ? type->as_string_or("") : "";
        if (from == Protocol::realtime) {
            if (event == "response.text.delta" || event == "response.audio_transcript.delta" ||
                event == "response.output_text.delta" || event == "response.output_audio_transcript.delta")
                transcript(doc.get("delta"), false);
            else if (event == "response.text.done" || event == "response.audio_transcript.done" ||
                     event == "response.output_text.done" || event == "response.output_audio_transcript.done")
                transcript(doc.get("text") ? doc.get("text") : doc.get("transcript"), true);
            else if (event == "response.output_audio.delta" || event == "response.audio.delta") voice(doc.get("delta"));
            else if (event == "input_audio_buffer.speech_started" || event == "input_audio_buffer.speech_stopped")
                emit("live.activity", Object{{"who", "user"}, {"active", event.ends_with("started")},
                                            {"interrupted", event.ends_with("started")}});
            return;
        }
        if (auto content = doc.get("serverContent")) {
            if (auto input = content->get("inputTranscription")) transcript(input->get("text"), false, true);
            const auto* output = content->get("outputTranscription");
            if (output) transcript(output->get("text"), false);
            if (auto turn = content->get("modelTurn")) {
                const auto parts = turn->get("parts");
                const auto complete = content->get("turnComplete");
                if (parts && parts->is_array()) for (const auto& part : parts->as_array()) {
                    if (!output) transcript(part.get("text"), complete && complete->as_bool());
                    if (const auto* blob = part.get("inlineData"); blob && blob->is_object()) {
                        const auto* mime = blob->get("mimeType");
                        if (mime && mime->is_string() &&
                            (mime->as_string() == "audio/pcm" || mime->as_string() == "audio/pcm;rate=24000"))
                            voice(blob->get("data"));
                    }
                }
            }
            if (const auto* interrupted = content->get("interrupted"); interrupted && interrupted->as_bool())
                emit("live.activity", Object{{"who", "agent"}, {"active", false}, {"interrupted", true}});
        }
    }
};

LiveController::LiveController(LiveCallbacks cb) : impl_(std::make_shared<Impl>(std::move(cb))) {}
LiveController::~LiveController() { stop(false); }

bool LiveController::is_active() const {
    return impl_->active.load();
}

std::string LiveController::active_provider() const {
    std::lock_guard lock(impl_->mu);
    return impl_->provider;
}

void LiveController::discard_pending_media() {
    std::lock_guard lock(impl_->mu);
    impl_->outbox.clear();
    impl_->queued = 0;
    impl_->last_image = 0;
}

void LiveController::start(const std::string& provider_spec, bool speak, const std::string& live_id) {
    auto impl = impl_;
    std::lock_guard transition(impl->lifecycle);
    stop(false);
    if (!impl->cb.privacy_held || impl->cb.privacy_held()) {
        stop(true, "无法核实共享窗口的隐私状态，已拒绝实时协作。");
        return;
    }
    const auto spec = provider_spec.empty() ? "gemini-live:gemini-live-1" : provider_spec;
    const auto split = spec.find(':');
    const auto vendor = spec.substr(0, split);
    const auto model = split == spec.npos ? "" : spec.substr(split + 1);
    uint64_t gen;
    {
        std::lock_guard lock(impl->mu);
        gen = ++impl->generation;
        impl->provider = spec;
        impl->live_id = live_id;
        impl->speak = speak;
        impl->last_image = 0;
        impl->fake = vendor == "fake";
        impl->cancel = false;
    }
    auto ready = [impl, spec, live_id, gen] {
        if (impl->cancel || impl->cb.privacy_held()) throw std::runtime_error("隐私保护已暂停共享。");
        double fps;
        {
            std::lock_guard lock(impl->mu);
            if (gen != impl->generation) return;
            impl->active = true;
            fps = impl->fake ? 2.0 : impl->protocol == Protocol::realtime ? 0.5 : 1.0;
        }
        if (impl->cb.emit) {
            Object obj{{"on", true}, {"provider", spec}, {"fps", fps},
                       {"audio_rate", 24000}, {"audio_kind", 4}};
            if (!live_id.empty()) obj["live_id"] = live_id;
            impl->cb.emit("live.state", obj);
        }
    };
    try {
        if (vendor == "fake") {
            ready();
            if (impl->cb.emit) impl->cb.emit("live.transcript", Object{{"role", "agent"}, {"final", true},
                                                                        {"live_id", live_id}, {"text", "实时协作已就绪（本地测试模式）。"}});
            if (speak && impl->cb.voice) {
                const std::array<uint8_t, 1920> silence{};
                impl->cb.voice(silence.data(), silence.size());
            }
            return;
        }
        auto remote = setup(vendor, model, speak);
        {
            std::lock_guard lock(impl->mu);
            impl->protocol = remote.protocol;
        }
        impl->worker = std::thread([impl, gen, live_id, remote = std::move(remote), ready] {
            const char* disconnect_note = "实时协作已断开或因隐私保护暂停。";
            try {
                const bool interactions = remote.protocol == Protocol::duplex;
                std::string keepalive;
                if (interactions) {
                    const std::array<uint8_t, duplex::keepalive_pcm_bytes> silence{};
                    keepalive = duplex::media(false, fast::base64_encode(silence.data(), silence.size()));
                }
                duplex::Transcripts transcripts;
                ULONGLONG accept_by = 0;
                ULONGLONG last_audio_sent = 0;
                win::live_loop(remote.url, remote.headers, json::dump(remote.message), impl->cancel,
                    [&accept_by] { accept_by = GetTickCount64() + 12000; },
                    [&] {
                        if (impl->cb.privacy_held() || (!impl->active.load() && GetTickCount64() >= accept_by))
                            throw std::runtime_error("实时服务无法继续。");
                        std::lock_guard lock(impl->mu);
                        if (gen != impl->generation || (interactions && !impl->active.load())) return std::string{};
                        const auto cutoff = GetTickCount64();
                        while (!impl->outbox.empty()) {
                            auto item = std::move(impl->outbox.front());
                            impl->outbox.pop_front();
                            impl->queued -= item.payload.size();
                            if (cutoff - item.queued_at >= 500) continue;
                            if (item.audio) last_audio_sent = cutoff;
                            return std::move(item.payload);
                        }
                        if (interactions && cutoff - last_audio_sent >= duplex::keepalive_interval_ms) {
                            last_audio_sent = cutoff;
                            return keepalive;
                        }
                        return std::string{};
                    },
                    [&](const std::string& msg) {
                        const auto doc = json::parse(msg);
                        if (!doc || !doc->is_object()) return;
                        if (interactions) {
                            switch (duplex::lifecycle(*doc)) {
                                case duplex::Lifecycle::reconnect:
                                    disconnect_note = "实时服务要求重新连接。请重新启用实时协作。";
                                    throw std::runtime_error("实时服务要求重新连接。");
                                case duplex::Lifecycle::ended:
                                    disconnect_note = "实时协作已结束。";
                                    [[fallthrough]];
                                case duplex::Lifecycle::failed:
                                    throw std::runtime_error("实时服务已结束。");
                                case duplex::Lifecycle::created:
                                    if (!impl->active.load()) {
                                        last_audio_sent = GetTickCount64();
                                        ready();
                                    }
                                    return;
                                case duplex::Lifecycle::media:
                                    impl->handle_remote_text(gen, *doc, &transcripts);
                                    return;
                            }
                        }
                        const auto* type = doc->get("type");
                        const auto event = type ? type->as_string_or("") : "";
                        if (event == "error" || doc->contains("error")) throw std::runtime_error("实时协作服务出错。");
                        if (!impl->active.load()) {
                            if (remote.protocol == Protocol::gemini ? doc->contains("setupComplete") : event == "session.updated") ready();
                            return;
                        }
                        impl->handle_remote_text(gen, *doc, nullptr);
                    });
            } catch (...) { /* 远端响应可能包含隐私信息，不回显。 */ }
            {
                std::lock_guard lock(impl->mu);
                if (gen != impl->generation || impl->cancel) return;
                impl->active = false;
                impl->provider.clear();
                impl->outbox.clear();
                impl->queued = 0;
            }
            if (impl->cb.emit) {
                Object obj{{"on", false}, {"error", disconnect_note}};
                if (!live_id.empty()) obj["live_id"] = live_id;
                impl->cb.emit("live.state", obj);
            }
        });
    } catch (...) { stop(true, "无法启动实时协作，请检查模型、凭据与共享状态。"); }
}

void LiveController::stop(bool notify, const std::string& reason) {
    auto impl = impl_;
    std::lock_guard transition(impl->lifecycle);
    bool had_session;
    std::string live_id;
    {
        std::lock_guard lock(impl->mu);
        ++impl->generation;
        impl->cancel = true;
        had_session = !impl->provider.empty();
        live_id = impl->live_id;
        impl->active = false;
        impl->provider.clear();
        impl->live_id.clear();
        impl->outbox.clear();
        impl->queued = 0;
    }
    if (impl->worker.joinable()) impl->worker.join();
    if (notify && (had_session || !reason.empty()) && impl->cb.emit) {
        auto data = Value::object();
        data["on"] = false;
        if (!live_id.empty()) data["live_id"] = live_id;
        if (!reason.empty()) data["error"] = reason;
        impl->cb.emit("live.state", data);
    }
}

void LiveController::push_media(uint8_t kind, const uint8_t* bytes, size_t len) {
    auto impl = impl_;
    if (!impl->active.load() || !bytes || !len || (kind != 1 && kind != 4) || (kind == 4 && ((len & 1) || len > 96000)) ||
        len > 8 * 1024 * 1024 || !impl->cb.privacy_held || impl->cb.privacy_held()) return;
    Protocol protocol;
    uint64_t gen;
    {
        std::lock_guard lock(impl->mu);
        if (!impl->active.load() || impl->fake) return;
        gen = impl->generation;
        protocol = impl->protocol;
        if (kind == 1) {
            auto now = GetTickCount64();
            if (impl->last_image && now - impl->last_image < (protocol == Protocol::realtime ? 2000ULL : 1000ULL)) return;
            impl->last_image = now;
        }
    }
    auto message = packet(protocol, kind == 1, bytes, len);
    std::lock_guard lock(impl->mu);
    if (!impl->active.load() || impl->generation != gen || impl->outbox.size() >= 64 ||
        impl->queued + message.size() > 12 * 1024 * 1024) return;
    impl->queued += message.size();
    impl->outbox.push_back({std::move(message), GetTickCount64(), kind == 4});
}

}  // namespace ecu::live
