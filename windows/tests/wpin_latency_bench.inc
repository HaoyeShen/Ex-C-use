// Used by the native E2E harness in a separate, single-window latency run.
constexpr unsigned kLatencySamples = 20;
constexpr double kLatencyTargetMs = 50;

struct LatencyFrame {
    int64_t sequence = 0;
    int width = 0, height = 0;
    double received_at = 0;
    std::string jpeg;
};

std::optional<LatencyFrame> latency_observe(int port, int64_t after = 0,
                                            int timeout_ms = 10000, HANDLE stop = nullptr) {
    auto request = ecu::json::Value::object();
    request["op"] = "observe";
    if (after > 0) {
        request["if_seq"] = after;
        request["wait_ms"] = 35;
    }
    double arrived = 0;
    const auto response = screen_request(port, request, &arrived, timeout_ms, stop);
    const auto* value = response ? response->get("value") : nullptr;
    if (!value) return {};
    const auto* seq = value->get("seq");
    const auto* width = value->get("width");
    const auto* height = value->get("height");
    const auto* jpeg = value->get("jpeg");
    if (!seq || !width || !height || !jpeg || !jpeg->is_string() || seq->as_int() <= after ||
        width->as_int() < 8 || height->as_int() < 8 || width->as_int() > 8192 || height->as_int() > 8192) return {};
    return LatencyFrame{seq->as_int(), static_cast<int>(width->as_int()), static_cast<int>(height->as_int()),
                        arrived, jpeg->as_string()};
}

struct FixtureColorReader {
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;

    FixtureColorReader() {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(factory.GetAddressOf()));
    }

    int stage(const LatencyFrame& frame, POINT at) const {
        using Microsoft::WRL::ComPtr;
        if (!factory || frame.jpeg.empty() || frame.jpeg.size() > 16 * 1024 * 1024 ||
            at.x < 2 || at.y < 2 || at.x + 2 >= frame.width || at.y + 2 >= frame.height) return -1;
        constexpr DWORD format = CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT;
        const DWORD text_len = static_cast<DWORD>(frame.jpeg.size());
        DWORD bytes = 0;
        if (!CryptStringToBinaryA(frame.jpeg.data(), text_len, format, nullptr, &bytes, nullptr, nullptr) || !bytes)
            return -1;
        std::vector<BYTE> jpeg(bytes);
        if (!CryptStringToBinaryA(frame.jpeg.data(), text_len, format, jpeg.data(), &bytes, nullptr, nullptr)) return -1;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> bitmap;
        ComPtr<IWICFormatConverter> conversion;
        UINT w = 0, h = 0;
        if (FAILED(factory->CreateStream(stream.GetAddressOf())) || FAILED(stream->InitializeFromMemory(jpeg.data(), bytes)) ||
            FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                    decoder.GetAddressOf())) ||
            FAILED(decoder->GetFrame(0, bitmap.GetAddressOf())) || FAILED(bitmap->GetSize(&w, &h)) ||
            w != static_cast<UINT>(frame.width) || h != static_cast<UINT>(frame.height) ||
            FAILED(factory->CreateFormatConverter(conversion.GetAddressOf())) ||
            FAILED(conversion->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                          nullptr, 0.0, WICBitmapPaletteTypeCustom))) return -1;
        const WICRect rect{at.x - 2, at.y - 2, 5, 5};
        std::array<BYTE, 100> pixels{};
        if (FAILED(conversion->CopyPixels(&rect, 20, static_cast<UINT>(pixels.size()), pixels.data()))) return -1;
        int initial = 0, active = 0;
        for (size_t i = 0; i < pixels.size(); i += 4) {
            const auto b = pixels[i], g = pixels[i + 1], r = pixels[i + 2];
            initial += b > 19 && b < 87 && g < 62 && r < 58;
            active += b > 155 && r > 68 && r < 160 && g < 80;
        }
        return initial >= 23 ? 0 : active >= 23 ? 1 : -1;
    }
};

struct LatencyWitness {
    int64_t sequence = 0;
    double received_at = 0;
    double validated_at = 0;
};

LatencyWitness observe_fixture_change(int port, int64_t after, POINT position, int expected, double start,
                                      const FixtureColorReader& decoder) {
    while (now_s() - start < 2.0) {
        if (auto frame = latency_observe(port, after)) {
            after = frame->sequence;
            if (decoder.stage(*frame, position) == expected)
                return {frame->sequence, frame->received_at, now_s()};
        }
    }
    return {};
}

struct LatencyLane {
    unsigned passed = 0;
    unsigned under_target = 0;
    std::vector<double> action_ms, feedback_ms;
};

LatencyLane benchmark_latency_lane(ClientSession& session, const ScreenFixture& fixture, bool rtc, std::ofstream& csv) {
    const auto route = rtc ? "webrtc" : "background";
    FixtureColorReader validation;
    LatencyLane lane;
    for (unsigned i = 1; i <= kLatencySamples; ++i) {
        const auto before = latency_observe(session.hub_port());
        const auto prior_stage = fixture.stage();
        RECT bounds{};
        const auto screen_button = fixture.control_point(prior_stage == 0 ? 101 : 104);
        POINT patch{380, 272};  // Solid fixture background, clear of controls and the animation bar.
        if (!before || (prior_stage != 0 && prior_stage != 1) || !screen_button ||
            !GetWindowRect(fixture.window, &bounds) || !ClientToScreen(fixture.window, &patch)) {
            csv << route << ',' << i << ",invalid_initial_state,,,,,,,,\n";
            continue;
        }
        SessionSnapshot frame_size;
        frame_size.width = before->width;
        frame_size.height = before->height;
        const auto at = screen_frame_point(bounds, frame_size, *screen_button);
        const auto color_pos = screen_frame_point(bounds, frame_size, patch);
        if (!at || !color_pos || validation.stage(*before, *color_pos) != prior_stage) {
            csv << route << ',' << i << ",not_synchronized,,,,,,,,\n";
            continue;
        }

        const int target_stage = 1 - static_cast<int>(prior_stage);
        std::promise<double> dispatch;
        std::promise<void> ready;
        auto ready_signal = ready.get_future();
        auto observed = std::async(std::launch::async, [&, before_seq = before->sequence,
                                                       start = dispatch.get_future()]() mutable {
            const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            if (FAILED(com)) {
                ready.set_value();
                return LatencyWitness{};
            }
            struct Uninitialize { ~Uninitialize() { CoUninitialize(); } } uninitialize;
            const FixtureColorReader decoder;
            ready.set_value();
            return observe_fixture_change(session.hub_port(), before_seq, *color_pos, target_stage, start.get(), decoder);
        });
        double receipt_at = 0;
        bool ack = false;
        std::string detail;
        ready_signal.wait();
        const double started = now_s();
        dispatch.set_value(started);
        if (rtc) {
            ack = session.visual_step_for_test("click " + std::to_string(at->x) + " " + std::to_string(at->y), detail);
            receipt_at = now_s();
        } else {
            auto request = ecu::json::Value::object();
            request["op"] = "step";
            request["after_ms"] = 0;
            request["lines"] = ecu::json::Value::Array{
                "click " + std::to_string(at->x) + " " + std::to_string(at->y)};
            const auto result = screen_request(session.hub_port(), request, &receipt_at);
            ack = result && screen_click_executed(*result);
        }
        const auto changed = observed.get();
        const auto fixture_verified = changed.sequence > before->sequence &&
            wait_for(500, [&] { return fixture.stage() == target_stage; });
        const double action_ms = receipt_at > 0 ? (receipt_at - started) * 1000 : -1;
        const double visible_ms = changed.received_at > 0 ? (changed.received_at - started) * 1000 : -1;
        const double validation_ms = changed.received_at > 0 ? (changed.validated_at - changed.received_at) * 1000 : -1;
        const std::string_view status = !ack ? "unacknowledged" : !fixture_verified ? "no_changed_fixture_frame" : "passed";
        csv << route << ',' << i << ',' << status << ',' << prior_stage << ',' << target_stage << ',' << before->sequence
            << ',' << changed.sequence << ',' << action_ms << ',' << visible_ms << ',' << validation_ms << ','
            << (fixture_verified ? 1 : 0) << '\n';
        if (status == "passed") {
            ++lane.passed;
            lane.under_target += visible_ms < kLatencyTargetMs;
            lane.action_ms.push_back(action_ms);
            lane.feedback_ms.push_back(visible_ms);
        }
    }
    return lane;
}

ecu::json::Value latency_summary(const LatencyLane& lane) {
    auto result = ecu::json::Value::object();
    result["attempts"] = static_cast<int64_t>(kLatencySamples);
    result["passed"] = static_cast<int64_t>(lane.passed);
    result["under_50_ms"] = static_cast<int64_t>(lane.under_target);
    if (!lane.feedback_ms.empty()) {
        result["action_p50_ms"] = percentile(lane.action_ms, 50);
        result["action_p95_ms"] = percentile(lane.action_ms, 95);
        result["action_max_ms"] = *std::max_element(lane.action_ms.begin(), lane.action_ms.end());
        result["e2e_p50_ms"] = percentile(lane.feedback_ms, 50);
        result["e2e_p95_ms"] = percentile(lane.feedback_ms, 95);
        result["e2e_max_ms"] = *std::max_element(lane.feedback_ms.begin(), lane.feedback_ms.end());
    }
    return result;
}

int latency_benchmark(const fs::path& out, bool low_latency_window) {
    auto report = ecu::json::Value::object();
    const bool require_legacy_backend = low_latency_window && is_server_2012_r2();
    report["low_latency_window_requested"] = low_latency_window;
    report["low_latency_window_backend_required"] = require_legacy_backend;
    const auto finish = [&](int code, std::string_view phase) {
        report["ok"] = code == 0;
        report["exit_code"] = code;
        report["phase"] = std::string(phase);
        const auto json = ecu::json::dump(report) + "\n";
        if (!ecu::win::atomic_write(out / L"latency_report.json", json)) return 2;
        printf("%s", json.c_str());
        return code;
    };

    SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    const auto work = out / (L"latency-fixture-" + std::to_wstring(GetCurrentProcessId()) +
                             L"-" + std::to_wstring(GetTickCount64()));
    std::error_code error;
    if (!fs::create_directory(work, error)) return finish(2, "fixture_directory");
    ScreenFixture fixture;
    if (!fixture.launch(work, L"latency") || fixture.stage() != 0) return finish(2, "fixture_not_ready");
    std::ofstream csv(out / L"latency_samples.csv");
    if (!csv) return finish(2, "sample_output");
    csv << "route,attempt,status,initial_state,target_state,initial_seq,changed_seq,action_receipt_ms,"
           "e2e_ms,validation_ms,fixture_state_verified\n" << std::fixed << std::setprecision(3);

    ClientSession session;
    SessionConfig config;
    config.mode = "background";
    config.max_edge = 1280;
    config.low_latency_window = low_latency_window;
    std::string reason;
    const double starting = now_s();
    const bool background_ready = session.start(fixture.window, config, reason) && wait_for(5000, [&] {
        const auto frame = session.snapshot(false);
        return frame.connected && !frame.privacy_held && frame.last_seq;
    });
    const auto background_capture = session.snapshot(false);
    report["capture_backend"] = background_capture.capture_backend;
    report["low_latency_window_active"] = background_capture.low_latency_window;
    if (!background_ready) {
        if (!background_capture.hold_reason.empty()) report["hold_reason"] = background_capture.hold_reason;
        return finish(2, "background_startup");
    }
    if (require_legacy_backend && !is_legacy_low_latency_capture(background_capture))
        return finish(1, "background_low_latency_backend");
    // The client updates its snapshot before writing frame metadata and JPEG to the Hub.
    // Wait for a real Hub frame before starting action samples.
    constexpr ULONGLONG first_frame_limit_ms = 5000;
    const auto observe_started = GetTickCount64();
    ecu::win::Handle deadline(CreateWaitableTimerW(nullptr, TRUE, nullptr));
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(first_frame_limit_ms) * 10000;
    if (!deadline || !SetWaitableTimer(deadline.h, &due, 0, nullptr, nullptr, FALSE))
        return finish(2, "first_observation_timer");
    std::optional<LatencyFrame> first;
    int observe_attempts = 0;
    // Leave enough time for the bounded pipe connect in addition to cancellable I/O.
    while (GetTickCount64() - observe_started < first_frame_limit_ms - 1800) {
        const auto frame = session.snapshot(false);
        if (!frame.connected || frame.paused) break;
        if (!frame.privacy_held) {
            ++observe_attempts;
            auto candidate = latency_observe(session.hub_port(), 0, 400, deadline.h);
            if (candidate && !candidate->jpeg.empty() && candidate->received_at > 0) {
                first = std::move(candidate);
                break;
            }
        }
        Sleep(25);
    }
    const auto observed_client = session.snapshot(false);
    report["first_observe_attempts"] = observe_attempts;
    report["first_observe_wait_ms"] = static_cast<int64_t>(GetTickCount64() - observe_started);
    report["first_observe_client_seq"] = static_cast<int64_t>(observed_client.last_seq);
    if (!observed_client.hold_reason.empty()) report["first_observe_hold_reason"] = observed_client.hold_reason;
    if (!first) return finish(2, "first_observation");
    report["background_first_frame_ms"] = (first->received_at - starting) * 1000;
    report["frame_width"] = first->width;
    report["frame_height"] = first->height;
    report["recording"] = "separate --out E2E report";
    const auto background = benchmark_latency_lane(session, fixture, false, csv);
    report["background"] = latency_summary(background);

    const double starting_rtc = now_s();
    if (!session.set_realtime_visual(true, reason) || !wait_for(8000, [&] {
        const auto frame = session.snapshot(false);
        return frame.visual_ready && frame.visual_verified_frames;
    })) return finish(2, "webrtc_startup");
    report["webrtc_first_verified_frame_ms"] = (now_s() - starting_rtc) * 1000;
    const auto webrtc_capture = session.snapshot(false);
    report["webrtc_capture_backend"] = webrtc_capture.capture_backend;
    if (require_legacy_backend && !is_legacy_low_latency_capture(webrtc_capture))
        return finish(1, "webrtc_low_latency_backend");
    const auto webrtc = benchmark_latency_lane(session, fixture, true, csv);
    report["webrtc"] = latency_summary(webrtc);
    session.stop();
    csv.close();
    if (!csv) return finish(2, "sample_output");
    report["guard_stats"] = ecu::json::parse(wpin::client::uia_guard::debug_stats_json()).value_or(ecu::json::Value::object());
    report["met_50_ms_all_samples"] = background.under_target == kLatencySamples && webrtc.under_target == kLatencySamples;
    return finish(background.passed == kLatencySamples && webrtc.passed == kLatencySamples ? 0 : 1, "finished");
}
