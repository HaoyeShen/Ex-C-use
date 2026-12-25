#pragma once

#ifdef _WIN32

#include "ecu_speech.hpp"

#include <windows.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <mmdeviceapi.h>
#include <sapi.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace wpin::app {

// Owned and called on the event window's thread. Start only on an explicit
// record action. Keep the microphone state visible and call stop on cancel,
// window teardown, disconnect or privacy hold. Insert the returned UTF-8 text
// into the editable draft; its submission stays under the user's control.
class VoiceInput {
public:
    struct Update {
        std::string text;
        std::string error;
    };

    VoiceInput() = default;
    ~VoiceInput() { stop(); }
    VoiceInput(const VoiceInput&) = delete;
    VoiceInput& operator=(const VoiceInput&) = delete;

    bool active() const { return active_; }

    // language selects the matching Windows desktop speech pack (0 uses the
    // Windows UI language). No microphone or recognizer is opened at startup.
    bool start(HWND events, UINT message, std::string& error, LANGID language = 0) {
        error.clear();
        if (active_) return true;
        if (message < WM_APP || message > 0xBFFF ||
            GetWindowThreadProcessId(events, nullptr) != GetCurrentThreadId()) {
            error = "Voice input requires an application message on its window thread.";
            return false;
        }

        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(initialized)) {
            error = "Could not initialize local voice input.";
            return false;
        }
        owns_com_ = true;
        generation_ = next_generation_.fetch_add(1, std::memory_order_relaxed);
        const HRESULT opened = open(events, message, language ? language : GetUserDefaultUILanguage(), error);
        if (FAILED(opened)) {
            error = describe(error, opened);
            stop();
            return false;
        }

        active_ = true;
        error.clear();
        return true;
    }

    // Pass only parameters from the message supplied to start. Multiple SAPI
    // events may be delivered together. Update.text is the entire current draft.
    std::optional<Update> poll(WPARAM generation, LPARAM reserved) {
        if (!active_ || generation != generation_ || reserved != 0) return std::nullopt;
        return drain();
    }

    // Stop capturing and keep the last recognized draft, including any
    // hypothesis already received for the utterance that is still in progress.
    Update finish() {
        if (!active_) return {};
        if (const auto pending = drain(); pending && !pending->error.empty()) return *pending;
        Update result{draft(), {}};
        stop();
        return result;
    }

    void stop() {
        active_ = false;
        if (recognizer_) recognizer_->SetRecoState(SPRST_INACTIVE_WITH_PURGE);
        if (audio_) audio_->SetState(SPAS_CLOSED, 0);
        grammar_.Reset();
        context_.Reset();
        recognizer_.Reset();
        audio_.Reset();
        committed_.clear();
        pending_.clear();
        if (owns_com_) {
            CoUninitialize();
            owns_com_ = false;
        }
    }

private:
    template<class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    struct TaskFree {
        void operator()(void* p) const { CoTaskMemFree(p); }
    };

    // Use a specific Windows capture endpoint of microphone form factor.
    // This avoids a WinMM mapper selecting Stereo Mix or another line input.
    static HRESULT microphone_id(UINT& device) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(enumerator.GetAddressOf()));
        if (FAILED(hr)) return hr;

        ComPtr<IMMDevice> endpoint;
        hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, endpoint.GetAddressOf());
        if (FAILED(hr)) return hr;

        ComPtr<IPropertyStore> properties;
        hr = endpoint->OpenPropertyStore(STGM_READ, properties.GetAddressOf());
        if (FAILED(hr)) return hr;

        // PKEY_AudioEndpoint_FormFactor is declared but is not exported
        // by every supported Windows SDK import library.
        constexpr PROPERTYKEY form_factor{
            {0x1DA5D803, 0xD492, 0x4EDD, {0x8C, 0x23, 0xE0, 0xC0, 0xFF, 0xEE, 0x7F, 0x0E}}, 0};
        PROPVARIANT form{};
        hr = properties->GetValue(form_factor, &form);
        const bool is_mic = SUCCEEDED(hr) && form.vt == VT_UI4 &&
            (form.ulVal == Microphone || form.ulVal == Headset || form.ulVal == Handset);
        PropVariantClear(&form);
        if (!is_mic) return FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        wchar_t* raw_endpoint = nullptr;
        hr = endpoint->GetId(&raw_endpoint);
        const std::unique_ptr<wchar_t, TaskFree> endpoint_id(raw_endpoint);
        if (FAILED(hr)) return hr;
        if (!endpoint_id) return E_UNEXPECTED;

        const UINT count = waveInGetNumDevs();
        for (UINT id = 0; id < count; ++id) {
            const auto input = reinterpret_cast<HWAVEIN>(static_cast<UINT_PTR>(id));
            DWORD bytes = 0;
            if (waveInMessage(input, DRV_QUERYFUNCTIONINSTANCEIDSIZE,
                              reinterpret_cast<DWORD_PTR>(&bytes), 0) != MMSYSERR_NOERROR ||
                bytes < sizeof(wchar_t) || bytes > 65536) continue;
            std::vector<wchar_t> wave_id(bytes / sizeof(wchar_t) + 1, L'\0');
            if (waveInMessage(input, DRV_QUERYFUNCTIONINSTANCEID,
                              reinterpret_cast<DWORD_PTR>(wave_id.data()), bytes) == MMSYSERR_NOERROR &&
                std::wcscmp(wave_id.data(), endpoint_id.get()) == 0) {
                device = id;
                return S_OK;
            }
        }
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }

    HRESULT open(HWND events, UINT message, LANGID language, std::string& error) {
        error = "No usable default microphone. Check Windows sound settings and microphone access.";
        UINT device = 0;
        HRESULT hr = microphone_id(device);
        if (SUCCEEDED(hr)) {
            hr = CoCreateInstance(__uuidof(SpMMAudioIn), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(audio_.GetAddressOf()));
        }
        if (SUCCEEDED(hr)) hr = audio_->SetDeviceId(device);
        if (FAILED(hr)) return hr;

        error = "Windows local speech recognition is unavailable. Install its desktop speech pack for this language.";
        hr = CoCreateInstance(__uuidof(SpInprocRecognizer), nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(recognizer_.GetAddressOf()));
        if (FAILED(hr)) return hr;

        // Select the Microsoft desktop recognizer by token ID, rather than
        // invoking a user-installed recognizer or the cloud dictation API.
        ComPtr<ISpObjectToken> engine;
        hr = CoCreateInstance(__uuidof(SpObjectToken), nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(engine.GetAddressOf()));
        if (FAILED(hr)) return hr;
        const std::wstring token = std::wstring(SPCAT_RECOGNIZERS) + L"\\Tokens\\MS-" +
                                   std::to_wstring(language) + L"-80-DESK";
        hr = engine->SetId(SPCAT_RECOGNIZERS, token.c_str(), FALSE);
        if (SUCCEEDED(hr)) hr = recognizer_->SetRecognizer(engine.Get());
        if (FAILED(hr)) return hr;

        error = "Could not start local microphone recognition. Check microphone access and whether another app is using it.";
        hr = recognizer_->SetInput(audio_.Get(), TRUE);
        if (SUCCEEDED(hr)) hr = recognizer_->CreateRecoContext(context_.GetAddressOf());
        if (SUCCEEDED(hr)) hr = context_->SetNotifyWindowMessage(events, message, generation_, 0);
        constexpr ULONGLONG interest = SPFEI(SPEI_RECOGNITION) | SPFEI(SPEI_HYPOTHESIS) | SPFEI(SPEI_END_SR_STREAM);
        if (SUCCEEDED(hr)) hr = context_->SetInterest(interest, interest);
        if (SUCCEEDED(hr)) hr = context_->CreateGrammar(1, grammar_.GetAddressOf());
        if (SUCCEEDED(hr)) {
            error = "The installed Windows speech pack could not load local dictation.";
            hr = grammar_->LoadDictation(nullptr, SPLO_STATIC);
        }
        if (FAILED(hr)) return hr;

        error = "Could not open the microphone. Check Windows microphone access.";
        return grammar_->SetDictationState(SPRS_ACTIVE);
    }

    static std::string describe(const std::string& prefix, HRESULT hr) {
        char code[16]{};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(static_cast<DWORD>(hr)));
        return prefix + " (" + code + ")";
    }

    static std::string recognized_text(ISpRecoResult& result) {
        wchar_t* raw = nullptr;
        const HRESULT hr = result.GetText(SP_GETWHOLEPHRASE, SP_GETWHOLEPHRASE, TRUE, &raw, nullptr);
        const std::unique_ptr<wchar_t, TaskFree> words(raw);
        if (FAILED(hr) || !words) return {};
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, words.get(), -1,
                                              nullptr, 0, nullptr, nullptr);
        if (bytes < 2) return {};
        std::string text(static_cast<size_t>(bytes), '\0');
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, words.get(), -1,
                                 text.data(), bytes, nullptr, nullptr)) return {};
        text.pop_back();
        return ecu::speech::clean(text);
    }

    static void clear_event(const SPEVENT& event) {
        switch (event.elParamType) {
            case SPET_LPARAM_IS_TOKEN:
            case SPET_LPARAM_IS_OBJECT:
                if (event.lParam) reinterpret_cast<IUnknown*>(event.lParam)->Release();
                break;
            case SPET_LPARAM_IS_POINTER:
            case SPET_LPARAM_IS_STRING:
                CoTaskMemFree(reinterpret_cast<void*>(event.lParam));
                break;
            default:
                break;
        }
    }

    static void append(std::string& first, const std::string& next) {
        if (next.empty()) return;
        if (!first.empty()) first += ' ';
        first += next;
    }

    std::string draft() const {
        std::string text = committed_;
        append(text, pending_);
        return text;
    }

    std::optional<Update> drain() {
        bool changed = false;
        HRESULT failure = S_OK;
        for (;;) {
            SPEVENT event{};
            ULONG got = 0;
            const HRESULT hr = context_->GetEvents(1, &event, &got);
            if (FAILED(hr)) { failure = hr; break; }
            if (!got) break;
            if (event.eEventId == SPEI_END_SR_STREAM) {
                failure = static_cast<HRESULT>(event.lParam);
                if (SUCCEEDED(failure)) failure = HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
            } else if (event.elParamType == SPET_LPARAM_IS_OBJECT && event.lParam) {
                std::string text = recognized_text(*reinterpret_cast<ISpRecoResult*>(event.lParam));
                if (event.eEventId == SPEI_RECOGNITION) {
                    append(committed_, text);
                    pending_.clear();
                } else {
                    pending_ = std::move(text);
                }
                changed = true;
            }
            clear_event(event);
            if (FAILED(failure)) break;
        }
        if (FAILED(failure)) {
            Update result{draft(), describe("Local microphone recognition ended.", failure)};
            stop();
            return result;
        }
        if (changed) return Update{draft(), {}};
        return std::nullopt;
    }

    inline static std::atomic<WPARAM> next_generation_{1};
    ComPtr<ISpMMSysAudio> audio_;
    ComPtr<ISpRecognizer> recognizer_;
    ComPtr<ISpRecoContext> context_;
    ComPtr<ISpRecoGrammar> grammar_;
    WPARAM generation_ = 0;
    bool owns_com_ = false;
    bool active_ = false;
    std::string committed_;
    std::string pending_;
};

}  // namespace wpin::app

#endif
