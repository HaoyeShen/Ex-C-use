#include "ecu_speech.hpp"
#include "ecu_http.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace ecu::speech;

int main() {
    assert(supported("whisper-local") && supported("whisper-local:models/small.en"));
    assert(!supported("whisper-local:bad\r\nfield") && !supported("other:secret"));
    for (auto name : {"whisper:small", "whisper:turbo", "parakeet:v3", "canary:180m-flash"})
        assert(supported(name));
    assert(normalize_language(" pt_BR ") == "pt" && normalize_language("AUTO").empty());
    assert(normalize_language("ZH-CN") == "zh");
    assert(clean("[BLANK_AUDIO] (noise) *clapping* ♪♫ ？！").empty());
    assert(clean(" \t请 [music]  打开\n应用。") == "请 打开 应用。");
    for (auto word : {"请停止播放音乐", "stop the timer", "stop meeting", "取消订单", "[stop]", "continue"})
        assert(!is_stop(word));
    for (auto word : {"停止。", "取消", "Hey, stop now, please!", "STOP STOP STOP", "Arrête ça !",
                      "تَوَقَّف", "やめて", "멈춰", "стоп!", "बंद करो"})
        assert(is_stop(word));

    std::string quiet(48000, '\0');
    assert(!heard_speech(quiet, microphone_rate));
    assert(transcribe("whisper-local", quiet, microphone_rate, "").text.empty());
    assert(transcribe("whisper-local", quiet, microphone_rate, "").error.empty());
    assert(!transcribe("whisper-local", std::string(max_pcm_bytes + 2, 'a'), 24000, "").error.empty());
    assert(!transcribe("whisper-local", "x", 24000, "").error.empty());
    int16_t samples[] = {0, 100, 200, 300, 400, 500};
    std::string raw(reinterpret_cast<char*>(samples), sizeof(samples));
    auto wave = resample(raw, 24000);
    assert(wave.size() == 4 && wave[0] == 0 && wave[1] * 32768 == 150 && wave[3] * 32768 == 450);
    assert(heard_speech(raw, 24000));
    auto up = resample(raw, 8000);
    assert(up.size() == 12 && up.back() * 32768 == 500);
    for (auto addr : {"file:///tmp/test", "http://localhost/", "http://127.0.0.1@example.invalid/",
                      "http://192.0.2.1/", "http://[::2]/", "http://user:pass@127.0.0.1:8178/v1",
                      "http://127.0.0.1:8178/v1?query", "http://127.0.0.1:8178/v1#fragment"}) {
        auto response = ecu::http::post_local_audio(addr, "test", "", nullptr);
        assert(response.status == 0 && response.error.starts_with("本机 Whisper"));
    }
    std::cout << "PASS test_ecu_speech (PCM16, silence cap, languages, stop words, loopback privacy)\n";
}
