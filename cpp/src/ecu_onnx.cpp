#include "ecu_speech.hpp"

#include "ecu_cli.hpp"
#include "ecu_json.hpp"

#include <onnxruntime/onnxruntime_cxx_api.h>

#ifdef _WIN32
#include "ecu_win.hpp"
#else
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace ecu::speech {
namespace {

namespace fs = std::filesystem;
using Tensor = Ort::Value;
using Values = std::vector<Tensor>;
using Shape = std::vector<int64_t>;

fs::path contents() {
#ifdef _WIN32
    return win::executable_dir();
#else
    char buf[4096];
    uint32_t count = sizeof(buf);
    if (_NSGetExecutablePath(buf, &count) != 0) throw Error("无法定位语音运行时。");
    auto dir = fs::canonical(buf).parent_path();
    return dir.filename() == "MacOS" ? dir.parent_path() : dir;
#endif
}

fs::path processors() { return contents() / "Resources/Speech"; }

void check_cancel(const std::atomic_bool* flag) {
    if (flag && flag->load()) throw Error("转写已取消。");
}

void require(bool valid) {
    if (!valid) throw Error("语音模型的格式与当前运行时不兼容，请重新安装模型。");
}

Ort::Env& environment() {
    static Ort::Env env(ORT_LOGGING_LEVEL_FATAL, "ecu");
    return env;
}

Ort::Session load(const fs::path& path) {
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(std::clamp(std::thread::hardware_concurrency(), 1u, 4u));
    options.SetInterOpNumThreads(1);
    options.SetLogSeverityLevel(4);
    options.AddConfigEntry("session.intra_op.allow_spinning", "0");
    return Ort::Session(environment(), path.c_str(), options);
}

const Ort::MemoryInfo& cpu() {
    static const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    return memory;
}

template <typename T>
Tensor tensor(T* data, size_t count, const Shape& shape) {
    return Tensor::CreateTensor<T>(cpu(), data, count, shape.data(), shape.size());
}

Tensor zeros(const Shape& shape) {
    Ort::AllocatorWithDefaultOptions allocator;
    auto out = Tensor::CreateTensor<float>(allocator, shape.data(), shape.size());
    size_t n = out.GetTensorTypeAndShapeInfo().GetElementCount();
    if (n) std::fill_n(out.GetTensorMutableData<float>(), n, 0.0f);
    return out;
}

using Input = std::pair<const char*, const Tensor&>;
Values run(Ort::Session& session, std::initializer_list<Input> inputs,
           std::initializer_list<const char*> names) {
    Ort::IoBinding io(session);
    for (const auto& [name, value] : inputs) io.BindInput(name, value);
    for (auto name : names) io.BindOutput(name, cpu());
    session.Run(Ort::RunOptions{nullptr}, io);
    auto values = io.GetOutputValues();
    require(values.size() == names.size());
    return values;
}

int64_t next_id(const Tensor& logits) {
    const auto info = logits.GetTensorTypeAndShapeInfo();
    auto shape = info.GetShape();
    require(!shape.empty() && shape.back() > 0 && info.GetElementCount() >= size_t(shape.back()));
    const auto* end = logits.GetTensorData<float>() + info.GetElementCount();
    const auto* start = end - shape.back();
    return std::max_element(start, end) - start;
}

Shape input_shape(Ort::Session& session, const std::string& key) {
    Ort::AllocatorWithDefaultOptions allocator;
    for (size_t i = 0; i < session.GetInputCount(); ++i) {
        if (session.GetInputNameAllocated(i, allocator).get() == key) {
            return session.GetInputTypeInfo(i).GetTensorTypeAndShapeInfo().GetShape();
        }
    }
    throw Error("语音模型缺少必要的输入。");
}

// Whisper's byte-level tokenizer represents each byte by a printable Unicode code point.
// Decode bytes before joining the pieces so Chinese characters may span several tokens.
std::string decode_bytes(std::string_view token) {
    static const auto table = [] {
        std::array<int, 512> map;
        map.fill(-1);
        int extra = 256;
        for (int b = 0; b < 256; ++b) {
            bool printable = (b >= 33 && b <= 126) || (b >= 161 && b <= 172) || b >= 174;
            map[printable ? b : extra++] = b;
        }
        return map;
    }();
    std::string bytes;
    for (size_t i = 0; i < token.size();) {
        unsigned point = static_cast<unsigned char>(token[i++]);
        if (point >= 128) {
            require((point & 0xe0) == 0xc0 && i < token.size());
            const unsigned tail = static_cast<unsigned char>(token[i++]);
            require((tail & 0xc0) == 0x80);
            point = ((point & 31) << 6) | (tail & 63);
        }
        require(point < table.size() && table[point] >= 0);
        bytes.push_back(static_cast<char>(table[point]));
    }
    return bytes;
}

struct Vocabulary {
    std::map<std::string, int64_t, std::less<>> special;
    std::vector<std::string> tokens;

    int64_t id(std::string_view token) const {
        auto it = special.find(token);
        require(it != special.end());
        return it->second;
    }

    void put(int64_t index, std::string piece, bool whisper) {
        require(index >= 0 && index < 100000);
        if (tokens.size() <= size_t(index)) tokens.resize(index + 1);
        if (piece.starts_with("<|") || piece == "<blk>" || piece == "<unk>" || piece == "<pad>") {
            special[piece] = index;
            return;
        }
        if (whisper) piece = decode_bytes(piece);
        else {
            for (size_t pos = 0; (pos = piece.find("▁", pos)) != std::string::npos; ++pos)
                piece.replace(pos, std::string_view("▁").size(), " ");
            if (piece == " ") special[piece] = index;
        }
        tokens[index] = std::move(piece);
    }

    Vocabulary(const fs::path& dir, bool whisper) {
        if (whisper) {
            for (auto filename : {"vocab.json", "added_tokens.json"}) {
                std::ifstream stream(dir / filename);
                std::string data(std::istreambuf_iterator<char>(stream), {});
                auto obj = json::parse(data);
                require(obj && obj->is_object());
                for (const auto& [piece, val] : obj->as_object()) put(val.as_int(-1), piece, true);
            }
        } else {
            std::ifstream stream(dir / "vocab.txt");
            std::string line;
            while (std::getline(stream, line)) {
                size_t space = line.rfind(' ');
                require(space != std::string::npos);
                put(std::stoll(line.substr(space + 1)), line.substr(0, space), false);
            }
        }
        require(!tokens.empty());
    }
};

struct Recognizer {
    std::string spec;
    fs::path folder;
    bool whisper;
    bool tdt;
    Vocabulary vocab;
    Ort::Session processor;
    Ort::Session encoder;
    Ort::Session decoder;

    Recognizer(std::string_view name, const fs::path& dir)
        : spec(name), folder(dir), whisper(spec.starts_with("whisper:")), tdt(spec == "parakeet:v3"),
          vocab(dir, whisper),
          processor(load(processors() / (!whisper ? "nemo128.onnx" :
                                         spec == "whisper:turbo" ? "whisper128.onnx" : "whisper80.onnx"))),
          encoder(load(dir / (whisper ? "encoder_model_quantized.onnx" :
                              tdt ? "encoder-model.int8.onnx" : "encoder-model.mix.onnx"))),
          decoder(load(dir / (whisper ? "decoder_model_merged_quantized.onnx" :
                              tdt ? "decoder_joint-model.int8.onnx" : "decoder-model.mix.onnx"))) {}

    std::string parakeet(Values& encoded, const std::atomic_bool* cancelled) {
        auto shape = encoded[0].GetTensorTypeAndShapeInfo().GetShape();
        const auto times = encoded[1].GetTensorData<int64_t>()[0];
        require(shape.size() == 3 && shape[0] == 1 && shape[1] > 0 && times <= shape[2]);
        const auto* features = encoded[0].GetTensorData<float>();
        Shape state = input_shape(decoder, "input_states_1");
        require(state.size() == 3 && state[0] > 0 && state[2] > 0);
        state[1] = 1;
        Tensor first = zeros(state), second = zeros(state);
        int32_t blank = static_cast<int32_t>(vocab.id("<blk>")), prev = blank, one = 1;
        std::vector<float> frame(shape[1]);
        auto x = tensor(frame.data(), frame.size(), {1, shape[1], 1});
        auto last = tensor(&prev, 1, {1, 1}), length = tensor(&one, 1, {1});
        std::string text;
        int repeated = 0;
        for (int64_t t = 0; t < times;) {
            check_cancel(cancelled);
            for (int64_t i = 0; i < shape[1]; ++i) frame[i] = features[i * shape[2] + t];
            auto out = run(decoder, {{"encoder_outputs", x}, {"targets", last}, {"target_length", length},
                                     {"input_states_1", first}, {"input_states_2", second}},
                           {"outputs", "output_states_1", "output_states_2"});
            const auto n = out[0].GetTensorTypeAndShapeInfo().GetElementCount();
            require(n > vocab.tokens.size());
            const auto* logits = out[0].GetTensorData<float>();
            const auto* durations = logits + vocab.tokens.size();
            const auto token = std::max_element(logits, durations) - logits;
            const auto jump = std::max_element(durations, logits + n) - durations;
            if (token != blank) {
                text += vocab.tokens.at(token);
                prev = static_cast<int32_t>(token);
                first = std::move(out[1]);
                second = std::move(out[2]);
                ++repeated;
            }
            if (jump > 0 || token == blank || repeated >= 10) {
                t += jump > 0 ? jump : 1;
                repeated = 0;
            }
        }
        return text;
    }

    std::string canary(Values& encoded, std::string_view language, const std::atomic_bool* cancelled) {
        const auto lang = vocab.id("<|" + std::string(language) + "|>");
        std::vector<int64_t> ids;
        for (auto key : {" ", "<|startofcontext|>", "<|startoftranscript|>", "<|emo:undefined|>"})
            ids.push_back(vocab.id(key));
        ids.insert(ids.end(), {lang, lang});
        for (auto key : {"<|pnc|>", "<|noitn|>", "<|notimestamp|>", "<|nodiarize|>"})
            ids.push_back(vocab.id(key));
        auto shape = input_shape(decoder, "decoder_mems");
        require(shape.size() == 4 && shape[0] > 0 && shape[3] > 0);
        auto memory = zeros({shape[0], 1, 0, shape[3]});
        std::string text;
        const auto eos = vocab.id("<|endoftext|>");
        for (size_t i = ids.size(); i < 1024; ++i) {
            check_cancel(cancelled);
            auto input = tensor(ids.data(), ids.size(), {1, int64_t(ids.size())});
            auto out = run(decoder, {{"input_ids", input}, {"encoder_embeddings", encoded[0]},
                                     {"encoder_mask", encoded[1]}, {"decoder_mems", memory}},
                           {"logits", "decoder_hidden_states"});
            auto token = next_id(out[0]);
            if (token == eos) break;
            text += vocab.tokens.at(token);
            ids.assign(1, token);
            memory = std::move(out[1]);
        }
        return text;
    }

    struct CacheEntry {
        std::string past;
        std::string present;
        Tensor state;
    };

    std::vector<CacheEntry> empty_cache() {
        std::vector<CacheEntry> entries;
        Ort::AllocatorWithDefaultOptions allocator;
        constexpr std::string_view prefix = "past_key_values.";
        for (size_t i = 0; i < decoder.GetInputCount(); ++i) {
            std::string name(decoder.GetInputNameAllocated(i, allocator).get());
            if (!name.starts_with(prefix)) continue;
            auto shape = decoder.GetInputTypeInfo(i).GetTensorTypeAndShapeInfo().GetShape();
            require(shape.size() == 4 && shape[1] > 0 && shape[3] > 0);
            entries.push_back({name, "present." + name.substr(prefix.size()), zeros({0, shape[1], 0, shape[3]})});
        }
        require(!entries.empty());
        return entries;
    }

    int64_t whisper_step(Tensor& features, std::vector<int64_t>& ids, std::vector<CacheEntry>& cache, bool reuse) {
        auto input = tensor(ids.data(), ids.size(), {1, int64_t(ids.size())});
        auto branch = tensor(&reuse, 1, {1});
        Ort::IoBinding io(decoder);
        io.BindInput("input_ids", input);
        io.BindInput("encoder_hidden_states", features);
        io.BindInput("use_cache_branch", branch);
        io.BindOutput("logits", cpu());
        for (const auto& entry : cache) {
            io.BindInput(entry.past.c_str(), entry.state);
            io.BindOutput(entry.present.c_str(), cpu());
        }
        decoder.Run(Ort::RunOptions{nullptr}, io);
        auto out = io.GetOutputValues();
        require(out.size() == cache.size() + 1);
        for (size_t i = 0; i < cache.size(); ++i) {
            // Cross-attention keys are only returned on the first pass.
            if (out[i + 1].GetTensorTypeAndShapeInfo().GetElementCount())
                cache[i].state = std::move(out[i + 1]);
        }
        return next_id(out[0]);
    }

    std::string whisper_text(Tensor& features, std::string_view language, const std::atomic_bool* cancelled) {
        auto bos = vocab.id("<|startoftranscript|>"), eos = vocab.id("<|endoftext|>");
        int64_t lang = 0;
        auto key = "<|" + std::string(language) + "|>";
        if (!language.empty() && vocab.special.contains(key)) lang = vocab.id(key);
        else {
            std::vector<int64_t> detect{bos};
            auto initial = empty_cache();
            lang = whisper_step(features, detect, initial, false);
        }
        auto cache = empty_cache();
        std::vector<int64_t> ids{bos, lang, vocab.id("<|transcribe|>"), vocab.id("<|notimestamps|>")};
        std::string text;
        for (size_t i = ids.size(); i < 448; ++i) {
            check_cancel(cancelled);
            auto token = whisper_step(features, ids, cache, ids.size() == 1);
            if (token == eos) break;
            text += vocab.tokens.at(token);
            ids.assign(1, token);
        }
        return text;
    }

    std::string recognize(std::span<float> samples, std::string_view language, const std::atomic_bool* cancelled) {
        check_cancel(cancelled);
        int64_t count = samples.size();
        auto input = tensor(samples.data(), samples.size(), {1, count});
        auto lengths = tensor(&count, 1, {1});
        auto mel = run(processor, {{"waveforms", input}, {"waveforms_lens", lengths}},
                       {"features", "features_lens"});
        check_cancel(cancelled);
        if (whisper) {
            auto encoded = run(encoder, {{"input_features", mel[0]}}, {"last_hidden_state"});
            check_cancel(cancelled);
            return whisper_text(encoded[0], language, cancelled);
        }
        auto encoded = run(encoder, {{"audio_signal", mel[0]}, {"length", mel[1]}},
                           {tdt ? "outputs" : "encoder_embeddings", tdt ? "encoded_lengths" : "encoder_mask"});
        return tdt ? parakeet(encoded, cancelled) : canary(encoded, language, cancelled);
    }
};

}  // namespace

bool runtime_available() {
    try {
        const char* force = std::getenv("EX_C_USE_STT_RUNTIME");
        if (force && std::string_view(force) == "0") return false;
        for (auto name : {"nemo128.onnx", "whisper80.onnx", "whisper128.onnx"})
            if (!fs::is_regular_file(fs::symlink_status(processors() / name))) return false;
        return OrtGetApiBase()->GetApi(ORT_API_VERSION) != nullptr;
    } catch (...) { return false; }
}

std::string infer(std::string_view spec, std::span<float> waveform, std::string_view language,
                  const std::atomic_bool* cancelled) {
    if (!runtime_available()) throw Error("未找到本地语音运行时，请重新安装 Ex C-use。");
    (void)environment();
    (void)cpu();
    // Single resident model, with serialized decoding and per-utterance state.
    static std::mutex mutex;
    static std::unique_ptr<Recognizer> active;
    std::lock_guard lock(mutex);
    check_cancel(cancelled);
    auto dir = cli::model_folder(spec, false);
    if (!active || active->spec != spec || active->folder != dir) {
        active.reset();
        dir = cli::model_folder(spec, true);
        check_cancel(cancelled);
        active = std::make_unique<Recognizer>(spec, dir);
    }
    std::string result;
    // Whisper's feature extractor pads/crops to exactly 30 seconds.
    while (!waveform.empty()) {
        auto n = std::min<size_t>(waveform.size(), active->whisper ? model_rate * 30 : waveform.size());
        auto piece = active->recognize(waveform.first(n), language, cancelled);
        if (!piece.empty() && !result.empty()) result += " ";
        result += piece;
        waveform = waveform.subspan(n);
    }
    return result;
}

}  // namespace ecu::speech
