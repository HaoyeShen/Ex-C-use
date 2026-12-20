#import <Foundation/Foundation.h>

#include "ecu_live.hpp"
#include "ecu_fast.hpp"
#include "ecu_planner.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace ecu::live {
namespace {

std::string env_or_empty(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

std::pair<std::string, std::string> split_spec(const std::string& s) {
    auto pos = s.find(':');
    if (pos == std::string::npos) return {s, ""};
    return {s.substr(0, pos), s.substr(pos + 1)};
}

std::string redact_url_err(const std::string& msg) {
    auto q = msg.find("key=");
    if (q == std::string::npos) return msg;
    std::string out = msg;
    auto amp = out.find('&', q);
    if (amp == std::string::npos) return out.substr(0, q + 4) + "***";
    return out.substr(0, q + 4) + "***" + out.substr(amp);
}

std::string to_wss(const std::string& base) {
    if (base.rfind("https://", 0) == 0) return "wss://" + base.substr(8);
    if (base.rfind("http://", 0) == 0) return "ws://" + base.substr(7);
    return base;
}

std::string strip_slash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

NSString* to_ns(const std::string& s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
}

}  // namespace

struct LiveController::Impl {
    NSURLSession* session = nil;
    NSURLSessionWebSocketTask* ws_task = nil;
    std::string backend_kind;  // "fake", "gemini", "openai"
    int audio_rate = 24000;
    uint64_t last_frame_ms = 0;

    void close_ws() {
        @autoreleasepool {
            if (ws_task) {
                [ws_task cancelWithCloseCode:NSURLSessionWebSocketCloseCodeNormalClosure reason:nil];
                ws_task = nil;
            }
            if (session) {
                [session invalidateAndCancel];
                session = nil;
            }
        }
    }
};

LiveController::LiveController(LiveCallbacks cb)
    : impl_(std::make_unique<Impl>()), cb_(std::move(cb)) {}

LiveController::~LiveController() {
    stop(false);
}

std::string LiveController::active_provider() const {
    std::lock_guard<std::mutex> lock(mu_);
    return provider_;
}

void LiveController::start(const std::string& provider_spec, bool speak) {
    if (cb_.privacy_held && cb_.privacy_held()) {
        ecu::json::Value err = ecu::json::Value::object();
        err["on"] = false;
        err["error"] = "屏幕隐私保护正在锁定当前会话，无法开启实时协作。";
        if (cb_.emit) cb_.emit("live.state", err);
        return;
    }

    stop(false);

    std::string spec = provider_spec.empty() ? "gemini-live:gemini-2.5-flash-native-audio-preview" : provider_spec;
    auto [vendor, model] = split_spec(spec);

    uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ++generation_;
        gen = generation_;
        provider_ = spec;
        speak_ = speak;
        impl_->last_frame_ms = 0;
    }

    if (vendor == "fake") {
        {
            std::lock_guard<std::mutex> lock(mu_);
            impl_->backend_kind = "fake";
            impl_->audio_rate = 24000;
        }
        active_.store(true);
        ecu::json::Value st = ecu::json::Value::object();
        st["on"] = true;
        st["provider"] = spec;
        st["fps"] = 2.0;
        st["audio_rate"] = 24000;
        st["audio_kind"] = 4;
        if (cb_.emit) cb_.emit("live.state", st);

        ecu::json::Value tr = ecu::json::Value::object();
        tr["role"] = "agent";
        tr["text"] = "实时协作已就绪（本地测试模式）。";
        tr["final"] = true;
        if (cb_.emit) cb_.emit("live.transcript", tr);
        return;
    }

    std::string ws_url;
    std::map<std::string, std::string> headers;
    std::string kind;
    ecu::json::Value init_msg;

    if (vendor == "gemini" || vendor == "gemini-live" || vendor == "google") {
        std::string key = env_or_empty("GEMINI_API_KEY");
        if (key.empty()) key = env_or_empty("GOOGLE_API_KEY");
        if (key.empty()) {
            ecu::json::Value st = ecu::json::Value::object();
            st["on"] = false;
            st["provider"] = spec;
            st["error"] = "未配置 GEMINI_API_KEY，无法连接 Gemini Live 实时语音。";
            if (cb_.emit) cb_.emit("live.state", st);
            return;
        }
        if (model.empty()) model = "gemini-2.5-flash-native-audio-preview";
        if (model.rfind("models/", 0) == 0) model = model.substr(7);
        std::string base = strip_slash(env_or_empty("GEMINI_BASE_URL"));
        if (base.empty()) base = "https://generativelanguage.googleapis.com";
        ws_url = to_wss(base) + "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=" + key;
        kind = "gemini";

        init_msg = ecu::json::Value::object();
        ecu::json::Value setup = ecu::json::Value::object();
        setup["model"] = "models/" + model;
        ecu::json::Value gen_cfg = ecu::json::Value::object();
        ecu::json::Value mods = ecu::json::Value::array();
        mods.as_array().push_back(speak ? "AUDIO" : "TEXT");
        gen_cfg["responseModalities"] = std::move(mods);
        setup["generationConfig"] = std::move(gen_cfg);

        ecu::json::Value sys = ecu::json::Value::object();
        ecu::json::Value sparts = ecu::json::Value::array();
        ecu::json::Value sp = ecu::json::Value::object();
        sp["text"] = "You are Ex C-use (ECU), a concise macOS voice and screen assistant. "
                     "Reply in Chinese when addressed in Chinese, keep replies brief, "
                     "and invoke function tools when action is requested.";
        sparts.as_array().push_back(std::move(sp));
        sys["parts"] = std::move(sparts);
        setup["systemInstruction"] = std::move(sys);

        init_msg["setup"] = std::move(setup);
    } else if (vendor == "openai" || vendor == "openai-realtime" || vendor == "qwen" || vendor == "qwen-realtime") {
        const bool is_qwen = (vendor == "qwen" || vendor == "qwen-realtime");
        std::string key = env_or_empty(is_qwen ? "DASHSCOPE_API_KEY" : "OPENAI_API_KEY");
        if (key.empty()) {
            ecu::json::Value st = ecu::json::Value::object();
            st["on"] = false;
            st["provider"] = spec;
            st["error"] = std::string("未配置 ") + (is_qwen ? "DASHSCOPE_API_KEY" : "OPENAI_API_KEY") + "，无法开启实时协作。";
            if (cb_.emit) cb_.emit("live.state", st);
            return;
        }
        if (model.empty()) model = is_qwen ? "qwen-omni-turbo-realtime" : "gpt-realtime";
        std::string base = strip_slash(env_or_empty(is_qwen ? "DASHSCOPE_BASE_URL" : "OPENAI_BASE_URL"));
        if (base.empty()) base = is_qwen ? "https://dashscope.aliyuncs.com/api-ws/v1/realtime" : "https://api.openai.com/v1";
        if (base.find("/realtime") != std::string::npos) {
            ws_url = to_wss(base) + "?model=" + model;
        } else {
            ws_url = to_wss(base) + "/realtime?model=" + model;
        }
        headers["Authorization"] = "Bearer " + key;
        if (!is_qwen) headers["OpenAI-Beta"] = "realtime=v1";
        kind = "openai";

        init_msg = ecu::json::Value::object();
        init_msg["type"] = "session.update";
        ecu::json::Value sess = ecu::json::Value::object();
        ecu::json::Value mods = ecu::json::Value::array();
        mods.as_array().push_back("text");
        if (speak) mods.as_array().push_back("audio");
        sess["modalities"] = std::move(mods);
        sess["instructions"] = "You are Ex C-use (ECU), a concise macOS voice and screen assistant. "
                               "Keep replies brief and clear.";
        sess["input_audio_format"] = "pcm16";
        init_msg["session"] = std::move(sess);
    } else {
        ecu::json::Value st = ecu::json::Value::object();
        st["on"] = false;
        st["provider"] = spec;
        st["error"] = "不支持的实时协作模型提供方：" + spec;
        if (cb_.emit) cb_.emit("live.state", st);
        return;
    }

    @autoreleasepool {
        NSURL* url = [NSURL URLWithString:to_ns(ws_url)];
        if (!url) {
            ecu::json::Value st = ecu::json::Value::object();
            st["on"] = false;
            st["provider"] = spec;
            st["error"] = "实时协作服务地址无效";
            if (cb_.emit) cb_.emit("live.state", st);
            return;
        }
        NSMutableURLRequest* req = [NSMutableURLRequest requestWithURL:url];
        for (const auto& [k, v] : headers) {
            [req setValue:to_ns(v) forHTTPHeaderField:to_ns(k)];
        }
        NSURLSessionConfiguration* cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 15.0;
        NSURLSession* ns = [NSURLSession sessionWithConfiguration:cfg];
        NSURLSessionWebSocketTask* task = [ns webSocketTaskWithRequest:req];

        {
            std::lock_guard<std::mutex> lock(mu_);
            if (generation_ != gen) {
                [task cancel];
                [ns invalidateAndCancel];
                return;
            }
            impl_->session = ns;
            impl_->ws_task = task;
            impl_->backend_kind = kind;
            impl_->audio_rate = 24000;
        }

        [task resume];

        NSString* setupStr = to_ns(ecu::json::dump(init_msg));
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block NSError* sendErr = nil;
        [task sendMessage:[[NSURLSessionWebSocketMessage alloc] initWithString:setupStr]
        completionHandler:^(NSError* _Nullable error) {
            sendErr = error;
            dispatch_semaphore_signal(sem);
        }];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));

        if (sendErr) {
            std::string why = redact_url_err(sendErr.localizedDescription ? sendErr.localizedDescription.UTF8String : "连接失败");
            stop(false);
            ecu::json::Value st = ecu::json::Value::object();
            st["on"] = false;
            st["provider"] = spec;
            st["error"] = "实时协作连接失败：" + why;
            if (cb_.emit) cb_.emit("live.state", st);
            return;
        }

        active_.store(true);
        ecu::json::Value st = ecu::json::Value::object();
        st["on"] = true;
        st["provider"] = spec;
        st["fps"] = (kind == "gemini" ? 1.0 : 0.5);
        st["audio_rate"] = 24000;
        st["audio_kind"] = 4;
        if (cb_.emit) cb_.emit("live.state", st);

        std::thread([this, gen, task]() {
            while (active_.load()) {
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    if (generation_ != gen || impl_->ws_task != task) break;
                }
                dispatch_semaphore_t rsem = dispatch_semaphore_create(0);
                __block NSURLSessionWebSocketMessage* msg = nil;
                __block NSError* rerr = nil;
                [task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage* _Nullable m, NSError* _Nullable e) {
                    msg = m;
                    rerr = e;
                    dispatch_semaphore_signal(rsem);
                }];
                dispatch_semaphore_wait(rsem, DISPATCH_TIME_FOREVER);
                if (rerr || !msg) {
                    if (active_.load()) {
                        std::string why = rerr && rerr.localizedDescription
                                              ? redact_url_err(rerr.localizedDescription.UTF8String)
                                              : "实时连接已关闭";
                        stop(true, why);
                    }
                    break;
                }
                if (msg.type == NSURLSessionWebSocketMessageTypeString && msg.string) {
                    handle_remote_text(gen, msg.string.UTF8String);
                } else if (msg.type == NSURLSessionWebSocketMessageTypeData && msg.data) {
                    std::string s(static_cast<const char*>(msg.data.bytes), msg.data.length);
                    handle_remote_text(gen, s);
                }
            }
        }).detach();
    }
}

void LiveController::stop(bool notify, const std::string& error_reason) {
    bool was_active = active_.exchange(false);
    std::string old_provider;
    {
        std::lock_guard<std::mutex> lock(mu_);
        ++generation_;
        old_provider = provider_;
        provider_.clear();
        impl_->close_ws();
        impl_->backend_kind.clear();
    }
    if (notify && (was_active || !error_reason.empty())) {
        ecu::json::Value st = ecu::json::Value::object();
        st["on"] = false;
        if (!old_provider.empty()) st["provider"] = old_provider;
        if (!error_reason.empty()) st["error"] = error_reason;
        if (cb_.emit) cb_.emit("live.state", st);
    }
}

void LiveController::push_media(uint8_t kind, const uint8_t* payload, size_t len) {
    if (!active_.load() || !payload || len == 0 || (kind != 0x01 && kind != 0x04)) return;

    std::string bkind;
    NSURLSessionWebSocketTask* task = nil;
    uint64_t now_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    {
        std::lock_guard<std::mutex> lock(mu_);
        bkind = impl_->backend_kind;
        task = impl_->ws_task;
        if (kind == 0x01) {
            uint64_t min_interval = (bkind == "gemini" ? 1000ULL : 2000ULL);
            if (now_ms - impl_->last_frame_ms < min_interval) return;
            impl_->last_frame_ms = now_ms;
        }
    }

    if (bkind == "fake") {
        // Fake mode ignores binary stream pressure cleanly; responds on fake input hooks if needed.
        return;
    }
    if (!task) return;

    ecu::json::Value out = ecu::json::Value::object();
    std::string b64 = ecu::fast::base64_encode(payload, len);
    if (bkind == "gemini") {
        ecu::json::Value ri = ecu::json::Value::object();
        ecu::json::Value chunks = ecu::json::Value::array();
        ecu::json::Value chunk = ecu::json::Value::object();
        chunk["mimeType"] = (kind == 0x01) ? "image/jpeg" : "audio/pcm;rate=16000";
        chunk["data"] = std::move(b64);
        chunks.as_array().push_back(std::move(chunk));
        ri["mediaChunks"] = std::move(chunks);
        out["realtimeInput"] = std::move(ri);
    } else if (bkind == "openai") {
        if (kind == 0x01) {
            out["type"] = "conversation.item.create";
            ecu::json::Value item = ecu::json::Value::object();
            item["type"] = "message";
            item["role"] = "user";
            ecu::json::Value content = ecu::json::Value::array();
            ecu::json::Value img = ecu::json::Value::object();
            img["type"] = "input_image";
            img["image_url"] = "data:image/jpeg;base64," + b64;
            content.as_array().push_back(std::move(img));
            item["content"] = std::move(content);
            out["item"] = std::move(item);
        } else {
            out["type"] = "input_audio_buffer.append";
            out["audio"] = std::move(b64);
        }
    } else {
        return;
    }

    @autoreleasepool {
        NSString* s = to_ns(ecu::json::dump(out));
        [task sendMessage:[[NSURLSessionWebSocketMessage alloc] initWithString:s]
        completionHandler:^(NSError* _Nullable) {}];
    }
}

void LiveController::handle_remote_text(uint64_t gen, const std::string& json_text) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (generation_ != gen) return;
    }
    auto parsed = ecu::json::parse(json_text);
    if (!parsed || !parsed->is_object()) return;

    // Gemini Live BidiGenerateContent serverContent / toolCall
    if (const auto* sc = parsed->get("serverContent"); sc && sc->is_object()) {
        if (const auto* mt = sc->get("modelTurn"); mt && mt->is_object()) {
            if (const auto* parts = mt->get("parts"); parts && parts->is_array()) {
                for (const auto& p : parts->as_array()) {
                    if (!p.is_object()) continue;
                    if (const auto* tv = p.get("text"); tv && tv->is_string() && !tv->as_string().empty()) {
                        ecu::json::Value tr = ecu::json::Value::object();
                        tr["role"] = "agent";
                        tr["text"] = tv->as_string();
                        tr["final"] = sc->get("turnComplete") && sc->get("turnComplete")->as_bool();
                        if (cb_.emit) cb_.emit("live.transcript", tr);
                    }
                    if (const auto* inl = p.get("inlineData"); inl && inl->is_object()) {
                        const auto* dv = inl->get("data");
                        if (dv && dv->is_string() && cb_.emit) {
                            ecu::json::Value act = ecu::json::Value::object();
                            act["who"] = "agent";
                            act["active"] = true;
                            cb_.emit("live.activity", act);
                        }
                    }
                }
            }
        }
        if (const auto* it = sc->get("inputTranscription"); it && it->is_object()) {
            if (const auto* tv = it->get("text"); tv && tv->is_string()) {
                ecu::json::Value tr = ecu::json::Value::object();
                tr["role"] = "user";
                tr["text"] = tv->as_string();
                tr["final"] = false;
                if (cb_.emit) cb_.emit("live.transcript", tr);
            }
        }
    }

    // OpenAI Realtime text / transcript / delta events
    if (const auto* tv = parsed->get("type"); tv && tv->is_string()) {
        const std::string& t = tv->as_string();
        if (t == "response.text.delta" || t == "response.audio_transcript.delta") {
            if (const auto* dv = parsed->get("delta"); dv && dv->is_string()) {
                ecu::json::Value tr = ecu::json::Value::object();
                tr["role"] = "agent";
                tr["text"] = dv->as_string();
                tr["final"] = false;
                if (cb_.emit) cb_.emit("live.transcript", tr);
            }
        } else if (t == "response.text.done" || t == "response.audio_transcript.done") {
            const auto* dv = parsed->get("text") ? parsed->get("text") : parsed->get("transcript");
            if (dv && dv->is_string()) {
                ecu::json::Value tr = ecu::json::Value::object();
                tr["role"] = "agent";
                tr["text"] = dv->as_string();
                tr["final"] = true;
                if (cb_.emit) cb_.emit("live.transcript", tr);
            }
        } else if (t == "input_audio_buffer.speech_started") {
            ecu::json::Value act = ecu::json::Value::object();
            act["who"] = "user";
            act["active"] = true;
            if (cb_.emit) cb_.emit("live.activity", act);
        } else if (t == "input_audio_buffer.speech_stopped") {
            ecu::json::Value act = ecu::json::Value::object();
            act["who"] = "user";
            act["active"] = false;
            if (cb_.emit) cb_.emit("live.activity", act);
        } else if (t == "error") {
            std::string emsg = "实时协作服务返回错误";
            if (const auto* eo = parsed->get("error"); eo && eo->is_object()) {
                if (const auto* m = eo->get("message"); m && m->is_string()) emsg = m->as_string();
            }
            stop(true, emsg);
        }
    }
}

}  // namespace ecu::live
