#pragma once

#include "ecu_json.hpp"

namespace ecu::live::duplex {

inline constexpr std::string_view model_name = "gemini-live-duplex-1";
inline constexpr std::string_view endpoint = "/v1beta/interactions/live";
inline constexpr unsigned keepalive_interval_ms = 250;
inline constexpr size_t keepalive_pcm_bytes = 16000 * 2 / 10;  // 100 ms of mono PCM16.

inline json::Value create(std::string_view model, std::string_view instruction) {
    using Object = json::Value::Object;
    return Object{{"event_type", "interaction.create"}, {"model", model}, {"store", false},
                  {"system_instruction", instruction}, {"generation_config", Object{
                      {"audio_config", Object{{"input_stream", "audio/pcm;rate=16000"}}}
                  }}};
}

inline std::string media(bool image, std::string encoded) {
    json::Value::Object event{{"event_type", image ? "input.video.append" : "input.audio.append"},
                              {"data", std::move(encoded)}};
    if (image) event["mime_type"] = "image/jpeg";
    return json::dump(event);
}

inline std::string_view string_field(const json::Value& event, std::string_view field) {
    const auto* value = event.get(field);
    return value && value->is_string() ? std::string_view(value->as_string()) : std::string_view{};
}

enum class Lifecycle { media, created, ended, failed, reconnect };

inline Lifecycle lifecycle(const json::Value& event) {
    const auto type = string_field(event, "event_type");
    if (type == "interaction.created" && !string_field(event, "interaction_id").empty())
        return Lifecycle::created;
    if (type == "interaction.requires_reconnection") return Lifecycle::reconnect;
    if (type == "interaction.completed" || type == "interaction.cancelled") return Lifecycle::ended;
    if (type == "error" || event.contains("error")) return Lifecycle::failed;
    if (type == "interaction.status_update") {
        const auto status = string_field(event, "status");
        if (status == "failed") return Lifecycle::failed;
        if (status == "completed" || status == "cancelled") return Lifecycle::ended;
    }
    return Lifecycle::media;
}

inline const json::Value* audio_data(const json::Value& event) {
    if (string_field(event, "event_type") != "output.audio.append") return nullptr;
    if (const auto* mime = event.get("mime_type")) {
        if (!mime->is_string() || (mime->as_string() != "audio/pcm;rate=24000" &&
                                   mime->as_string() != "audio/pcm")) return nullptr;
    }
    return event.get("data");
}

class Transcripts {
public:
    struct Result { std::string text; bool user; };

    std::optional<Result> update(const json::Value& event) {
        const auto type = string_field(event, "event_type");
        if (type != "output.transcript.start" && type != "output.transcript.delta" &&
            type != "output.transcript.stop") return std::nullopt;
        const auto id = string_field(event, "transcript_id");
        if (id.empty() || id.size() > 256) return std::nullopt;
        const auto source = string_field(event, "source");
        if (!source.empty() && source != "user" && source != "model") return std::nullopt;
        if (type == "output.transcript.start") {
            if (pending_.size() < 32) pending_.try_emplace(std::string(id), Result{{}, source == "user"});
            return std::nullopt;
        }
        auto found = pending_.find(id);
        if (found == pending_.end()) return std::nullopt;
        auto& result = found->second;
        if (type == "output.transcript.stop") {
            auto finished = std::move(result);
            pending_.erase(found);
            if (!finished.text.empty()) return finished;
            return std::nullopt;
        }
        if ((!source.empty() && result.user != (source == "user")) ||
            string_field(event, "transcription_type") == "interim") return std::nullopt;
        const auto text = string_field(event, "text");
        if (text.size() <= 8192 - result.text.size()) result.text.append(text);
        return std::nullopt;
    }

private:
    std::map<std::string, Result, std::less<>> pending_;
};

}  // namespace ecu::live::duplex
