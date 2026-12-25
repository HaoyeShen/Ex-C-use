#include "ecu_speech.hpp"

#include "ecu_cli.hpp"
#include "ecu_http.hpp"
#include "ecu_json.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#include "ecu_crypto.hpp"
#else
#include <CoreFoundation/CoreFoundation.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>

namespace ecu::speech {
namespace {

int16_t sample(std::string_view pcm, size_t i) {
    // macOS microphone frames and WAV samples are both little-endian signed PCM16.
    int16_t result;
    std::memcpy(&result, pcm.data() + i * 2, 2);
    return result;
}

bool pcm_format_ok(std::string_view pcm, int rate) {
    return rate >= 8000 && rate <= 96000 && pcm.size() % 2 == 0 &&
           pcm.size() <= static_cast<size_t>(rate) * max_seconds * 2;
}

std::string normalize_words(std::string_view input, bool fold) {
    if (input.empty() || input.size() > 65536 || input.find('\0') != std::string_view::npos) return {};
#ifdef _WIN32
    auto utf8 = win::normalize_words(input, fold);
#else
    auto value = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(input.data()),
                                        input.size(), kCFStringEncodingUTF8, false);
    if (!value) return {};
    auto text = CFStringCreateMutableCopy(nullptr, 0, value);
    CFRelease(value);
    if (fold) {
        CFStringLowercase(text, nullptr);
        CFStringNormalize(text, kCFStringNormalizationFormD);
    }
    auto whitespace = CFCharacterSetGetPredefined(kCFCharacterSetWhitespaceAndNewline);
    auto punctuation = CFCharacterSetGetPredefined(kCFCharacterSetPunctuation);
    auto combining = CFCharacterSetGetPredefined(kCFCharacterSetNonBase);
    auto letters = CFCharacterSetGetPredefined(kCFCharacterSetAlphaNumeric);
    auto n = CFStringGetLength(text);
    bool has_word = false, space = false;
    std::vector<UniChar> result;
    for (CFIndex i = 0; i < n; ++i) {
        auto ch = CFStringGetCharacterAtIndex(text, i);
        if (fold && CFCharacterSetIsCharacterMember(combining, ch)) continue;
        if (fold && ch == 0x2019) ch = '\'';
        if (CFCharacterSetIsCharacterMember(whitespace, ch) ||
            (fold && ch != '\'' && ch != '-' && CFCharacterSetIsCharacterMember(punctuation, ch))) {
            space = !result.empty();
            continue;
        }
        if (space) result.push_back(' ');
        space = false;
        result.push_back(ch);
        has_word |= CFCharacterSetIsCharacterMember(letters, ch);
    }
    CFRelease(text);
    if (!has_word) return {};
    auto out = CFStringCreateWithCharacters(nullptr, result.data(), result.size());
    std::string utf8(result.size() * 4 + 1, '\0');
    bool ok = CFStringGetCString(out, utf8.data(), utf8.size(), kCFStringEncodingUTF8);
    CFRelease(out);
    if (!ok) return {};
    utf8.resize(std::strlen(utf8.c_str()));
#endif
    if (fold) {
        utf8.erase(0, utf8.find_first_not_of(" '-"));
        utf8.erase(utf8.find_last_not_of(" '-") + 1);
    }
    return utf8;
}

std::string preferred_canary_language(std::string_view hint) {
    auto allowed = [](std::string_view lang) {
        return lang == "en" || lang == "de" || lang == "fr" || lang == "es";
    };
    if (allowed(hint)) return std::string(hint);
#ifdef _WIN32
    std::string selected = "en";
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
    if (GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH)) {
        const auto language = win::utf8(locale).substr(0, 2);
        if (allowed(language)) selected = language;
    }
#else
    auto languages = CFLocaleCopyPreferredLanguages();
    std::string selected = "en";
    if (languages) {
        for (CFIndex i = 0; i < CFArrayGetCount(languages); ++i) {
            char tag[64]{};
            auto name = static_cast<CFStringRef>(CFArrayGetValueAtIndex(languages, i));
            if (CFStringGetCString(name, tag, sizeof(tag), kCFStringEncodingUTF8)) {
                std::string code(tag);
                code = code.substr(0, code.find_first_of("-_"));
                if (allowed(code)) { selected = code; break; }
            }
        }
        CFRelease(languages);
    }
#endif
    return selected;
}

std::string wav16(std::span<const float> wave) {
    std::string data = "RIFF";
    auto word = [&](uint32_t x, int bytes) {
        for (int i = 0; i < bytes; ++i) data += static_cast<char>((x >> (8 * i)) & 255);
    };
    word(36 + wave.size() * 2, 4);
    data += "WAVEfmt ";
    word(16, 4);
    word(1, 2);
    word(1, 2);
    word(model_rate, 4);
    word(model_rate * 2, 4);
    word(2, 2);
    word(16, 2);
    data += "data";
    word(wave.size() * 2, 4);
    data.reserve(44 + wave.size() * 2);
    for (float x : wave) word(static_cast<uint16_t>(std::clamp(std::lround(x * 32768), -32768L, 32767L)), 2);
    return data;
}

std::string whisper_local(std::string_view spec, std::span<const float> wave, const std::string& language,
                          const std::atomic_bool* cancelled) {
    const char* custom = std::getenv("EX_C_USE_WHISPER_LOCAL_BASE_URL");
    std::string base = custom && *custom ? custom : "http://127.0.0.1:8178/v1";
    while (!base.empty() && base.back() == '/') base.pop_back();
    const auto separator = spec.find(':');
    std::string model = separator == std::string_view::npos ? "whisper-1" : std::string(spec.substr(separator + 1));
#ifdef _WIN32
    auto boundary = "ecu-" + crypto::random_hex(16);
#else
    auto boundary = "ecu-" + std::to_string(arc4random()) + "-" + std::to_string(arc4random());
#endif
    std::string body;
    auto field = [&](const std::string& name, const std::string& data) {
        body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n" + data + "\r\n";
    };
    field("model", model);
    field("response_format", "json");
    if (!language.empty()) field("language", language);
    body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\""
            "\r\nContent-Type: audio/wav\r\n\r\n";
    body += wav16(wave);
    body += "\r\n--" + boundary + "--\r\n";
    auto res = http::post_local_audio(base + "/audio/transcriptions", "multipart/form-data; boundary=" + boundary,
                                      body, cancelled);
    if (res.status >= 300 && res.status < 400) throw Error("已阻止本机 Whisper 将录音重定向到其他地址。");
    if (res.status < 200 || res.status >= 300 || !res.error.empty())
        throw Error("无法使用本机 Whisper，请检查本机服务及回环地址。");
    auto parsed = res.body.size() <= 65536 ? json::parse(res.body) : std::nullopt;
    auto text = parsed ? parsed->get("text") : nullptr;
    if (!text || !text->is_string()) throw Error("本机 Whisper 返回的转写结果无效。");
    return text->as_string();
}

}  // namespace

bool supported(std::string_view spec) {
    if (cli::is_local_model(spec) || spec == "whisper-local") return true;
    if (!spec.starts_with("whisper-local:")) return false;
    spec.remove_prefix(std::string_view("whisper-local:").size());
    return !spec.empty() && spec.size() <= 128 &&
           spec.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ./_-") == spec.npos;
}

std::string normalize_language(std::string_view hint) {
    std::string code(hint);
    code.erase(0, code.find_first_not_of(" \r\n\t"));
    code.erase(code.find_last_not_of(" \r\n\t") + 1);
    for (char& c : code) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (code.empty() || code == "auto" || code == "detect") return {};
    code = code.substr(0, code.find_first_of("-_"));
    if (code.size() < 2 || code.size() > 3 || code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != code.npos)
        throw Error("语言代码无效，请使用 zh、en 等语言代码或自动识别。");
    return code;
}

std::string clean(std::string_view text) {
    if (text.size() > 65536) return {};
    std::string words;
    for (size_t i = 0; i < text.size();) {
        char c = text[i];
        if (c == '[' || c == '(' || c == '*') {
            auto end = text.find(c == '[' ? ']' : c == '(' ? ')' : '*', i + 1);
            if (end != std::string_view::npos) { words += ' '; i = end + 1; continue; }
        }
        if (text.substr(i).starts_with("♪") || text.substr(i).starts_with("♫")) {
            words += ' ';
            i += 3;
            continue;
        }
        words += c;
        ++i;
    }
    return normalize_words(words, false);
}

bool is_stop(std::string_view text) {
    static const std::set<std::string> stops = [] {
        std::set<std::string> keys;
        for (auto word : {
            "stop", "stop it", "stop now", "stop that", "stop stop", "cancel", "cancel that", "cancel it",
            "abort", "halt", "never mind", "nevermind", "freeze", "arrête", "arrêtez", "arrête-toi",
            "arrête toi", "arrête ça", "stoppe", "annule", "annuler", "para", "pare", "detente", "alto",
            "cancela", "basta", "parar", "stopp", "abbrechen", "aufhören", "hör auf", "توقف", "وقف",
            "قف", "أوقف", "اوقف", "كفى", "إلغاء", "الغاء", "ألغ", "الغ", "रुको", "बंद करो", "रुक जाओ",
            "停", "停止", "停下", "别动", "取消", "止めて", "やめて", "ストップ", "止まれ", "멈춰",
            "그만", "정지", "стоп", "остановись", "хватит", "отмена"
        }) keys.insert(normalize_words(word, true));
        return keys;
    }();
    auto words = normalize_words(clean(text), true);
    for (bool changed = true; changed;) {
        changed = false;
        for (std::string polite : {"hey", "ok", "okay", "please", "ex c use", "s'il te plait", "por favor",
                                   "bitte", "من فضلك"}) {
            if (words.starts_with(polite + " ")) { words.erase(0, polite.size() + 1); changed = true; }
            if (words.ends_with(" " + polite)) { words.resize(words.size() - polite.size() - 1); changed = true; }
        }
    }
    if (words.empty()) return false;
    if (stops.contains(words)) return true;
    auto first = words.substr(0, words.find(' '));
    return stops.contains(first) && (words == first + " " + first || words == first + " " + first + " " + first);
}

bool heard_speech(std::string_view pcm, int rate) {
    if (!pcm_format_ok(pcm, rate)) return false;
    const size_t n = pcm.size() / 2;
    const size_t block = rate * 3 / 100;
    const double threshold = std::pow(10., -55. / 10.) * 32768. * 32768.;
    for (size_t i = 0; i < n; i += block) {
        size_t end = std::min(i + block, n);
        double sum = 0;
        for (size_t j = i; j < end; ++j) {
            double x = sample(pcm, j);
            sum += x * x;
        }
        if (sum > threshold * (end - i)) return true;
    }
    return false;
}

std::vector<float> resample(std::string_view pcm, int rate) {
    if (!pcm_format_ok(pcm, rate)) throw Error("录音格式无效或时长超过两分钟。");
    size_t n = pcm.size() / 2;
    std::vector<float> wave(n * model_rate / rate);
    for (size_t i = 0; i < wave.size(); ++i) {
        size_t j = i * rate / model_rate;
        double t = double(i * rate % model_rate) / model_rate;
        int a = sample(pcm, j), b = sample(pcm, std::min(n - 1, j + 1));
        wave[i] = static_cast<float>((a + (b - a) * t) / 32768.);
    }
    return wave;
}

Transcript transcribe(std::string_view spec, std::string_view pcm, int rate,
                      std::string_view hint, const std::atomic_bool* cancelled) {
    try {
        if (!pcm_format_ok(pcm, rate)) throw Error("录音格式无效或时长超过两分钟。");
        auto language = normalize_language(hint);
        if (pcm.size() < size_t(rate) / 5 || !heard_speech(pcm, rate)) return {};
        if (!supported(spec)) throw Error("未选择可用的本地转写服务，请使用系统听写或在「设置 → 语音」选择模型。");
        if (cancelled && cancelled->load()) return {};
        auto wave = resample(pcm, rate);
        if (spec == "canary:180m-flash") language = preferred_canary_language(language);
        std::string raw = spec.starts_with("whisper-local")
            ? whisper_local(spec, wave, language, cancelled) : infer(spec, wave, language, cancelled);
        if (cancelled && cancelled->load()) return {};
        std::string text = clean(raw);
        return {text, {}, is_stop(text)};
    } catch (const Error& e) {
        return {{}, e.what(), false};
    } catch (...) {
        // Neither transcripts, user paths nor low-level runtime errors belong in the UI/log.
        return {{}, "本地语音转写失败，请检查模型或改用系统听写。", false};
    }
}

}  // namespace ecu::speech
