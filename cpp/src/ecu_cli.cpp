#include "ecu_cli.hpp"

#include "ecu_http.hpp"
#include "ecu_speech.hpp"
#include "ecu_json.hpp"

#ifdef _WIN32
#include "ecu_win.hpp"
#include "ecu_crypto.hpp"
#else
#include <CommonCrypto/CommonDigest.h>
#endif
#include <algorithm>
#include <charconv>
#include <sys/stat.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace ecu::cli {
namespace {

namespace fs = std::filesystem;

struct ModelFile {
    std::string local_name;
    std::string remote_path;
    uint64_t bytes;
    std::string sha256;
};

struct LocalSpeechSpec {
    std::string spec;
    std::string folder;
    std::string repo;
    std::string revision;
    std::vector<ModelFile> files;
};

const std::vector<LocalSpeechSpec>& speech_models() {
    static const std::vector<LocalSpeechSpec> kModels = {
        {
            "parakeet:v3",
            "parakeet-tdt-0.6b-v3-int8",
            "istupakov/parakeet-tdt-0.6b-v3-onnx",
            "676e7dfc730a954fba4463b3c03611ab513fa273",
            {
                {"config.json", "config.json", 131, "7bca5613d27a6afbd685bc7fed04a216e75370c5e62db1d14dbd97bbdc8b29cd"},
                {"vocab.txt", "vocab.txt", 93939, "d58544679ea4bc6ac563d1f545eb7d474bd6cfa467f0a6e2c1dc1c7d37e3c35d"},
                {"decoder_joint-model.int8.onnx", "decoder_joint-model.int8.onnx", 18202004, "eea7483ee3d1a30375daedc8ed83e3960c91b098812127a0d99d1c8977667a70"},
                {"encoder-model.int8.onnx", "encoder-model.int8.onnx", 652183999, "6139d2fa7e1b086097b277c7149725edbab89cc7c7ae64b23c741be4055aff09"},
            },
        },
        {
            "canary:180m-flash",
            "canary-180m-flash-mix",
            "istupakov/canary-180m-flash-onnx",
            "a5a8427ca53ed2a2f3e7ef61b7bb5fe9c77b50cb",
            {
                {"config.json", "config.json", 193, "9aaa81c1b2c812b338e9ad4fbe008ce5e8f0dea54adcf7730b5409af0e494734"},
                {"vocab.txt", "vocab.txt", 53555, "2dae6fc7815f9640645e0c765522b278ee0cef49b482d91f6913e334628d3e77"},
                {"decoder-model.mix.onnx", "decoder-model.int8.onnx", 85230868, "ee46ef52e0c998483814808e6fac5e7bb004e1356aadd478b237fb15798fc5bd"},
                {"encoder-model.mix.onnx", "encoder-model.onnx", 497185209, "26bb3b5d51019dc52ab2896204e39544b1df38612c36a9f653db44380fa37bff"},
            },
        },
        {
            "whisper:small",
            "whisper-small-quantized",
            "onnx-community/whisper-small",
            "36050c46d777d46dc4b5f43f6d90574fc38f8732",
            {
                {"config.json", "config.json", 2227, "457854d452f17661e197d74aee12b8e74fb75ba30ebfaa7426d0d61ea1e08a18"},
                {"vocab.json", "vocab.json", 1036584, "50d6a919f0a0601d56a04eb583c780d18553aa388254ba3158eb6a00f13e2c1a"},
                {"added_tokens.json", "added_tokens.json", 34604, "9715fd2243b6f06a5858b5e32950d2853f73dd5bc201aafcf76f5082a2d8acd1"},
                {"encoder_model_quantized.onnx", "onnx/encoder_model_quantized.onnx", 92326160, "a43a83f3c5361cd591cfa7c36f14b43cf7cb22f47a415cc14a8d557be800fa92"},
                {"decoder_model_merged_quantized.onnx", "onnx/decoder_model_merged_quantized.onnx", 156750845, "ec07c3cbb64172c39791e26ee870a65ac22b458c36722bfe2776b3dbf741e0c9"},
            },
        },
        {
            "whisper:turbo",
            "whisper-large-v3-turbo-quantized",
            "onnx-community/whisper-large-v3-turbo",
            "360ebcde2559d60bb474678be3c1de9ef347d01a",
            {
                {"config.json", "config.json", 1332, "35cd83669f75bc2867f3b3a4461850392d5e308cd6ea951c3700539883c28df1"},
                {"vocab.json", "vocab.json", 1036558, "e2aa043ef015641d363d8288e7c241c85e36a5c761fb303598e0710233344387"},
                {"added_tokens.json", "added_tokens.json", 34648, "3c51f66c4c21f9e126970078f11ae77a78c74aee8df606ee9daba86e467108e0"},
                {"encoder_model_quantized.onnx", "onnx/encoder_model_quantized.onnx", 644822195, "d2f853dc3254fdc0079f55dd4433ea716ac98ec5574d3b475f288f2a77cebba9"},
                {"decoder_model_merged_quantized.onnx", "onnx/decoder_model_merged_quantized.onnx", 439936716, "61481bd3be3a445d5a4b9070e8f8b2c6cc4fbbbbdc9f0e7ed048a132b8b84e0d"},
            },
        },
    };
    return kModels;
}

fs::path speech_models_root() {
#ifdef _WIN32
    auto dir = win::environment("EX_C_USE_MODELS_DIR");
    if (!dir.empty()) {
        fs::path path = win::wide(dir);
        if (!path.is_absolute()) throw speech::Error("语音模型目录必须是绝对路径。");
        return path;
    }
    return win::app_dir() / L"models";
#else
    if (const char* env = std::getenv("EX_C_USE_MODELS_DIR"); env && *env) {
        std::string s = env;
        if (s.rfind("~/", 0) == 0) {
            const char* home = std::getenv("HOME");
            if (home) s = std::string(home) + s.substr(1);
        }
        return fs::path(s);
    }
    const char* home = std::getenv("HOME");
    return fs::path(home ? home : "/tmp") / "Library/Application Support/Ex C-use/models";
#endif
}

std::string sha256_hex_file(const fs::path& p, uint64_t* out_size = nullptr) {
#ifdef _WIN32
    return win::sha256_file(p, out_size);
#else
    std::ifstream in(p, std::ios::binary);
    if (!in) return "";
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    char buf[65536];
    uint64_t total = 0;
    while (in.good()) {
        in.read(buf, sizeof(buf));
        std::streamsize n = in.gcount();
        if (n > 0) {
            CC_SHA256_Update(&ctx, buf, static_cast<CC_LONG>(n));
            total += static_cast<uint64_t>(n);
        }
    }
    if (out_size) *out_size = total;
    unsigned char hash[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(hash, &ctx);
    static const char* kHex = "0123456789abcdef";
    std::string out(CC_SHA256_DIGEST_LENGTH * 2, '0');
    for (int i = 0; i < CC_SHA256_DIGEST_LENGTH; ++i) {
        out[i * 2] = kHex[(hash[i] >> 4) & 0xf];
        out[i * 2 + 1] = kHex[hash[i] & 0xf];
    }
    return out;
#endif
}

bool model_installed(const LocalSpeechSpec& m, const fs::path& root, bool verify = false) {
    const fs::path folder = root / m.folder;
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(folder, ec))) return false;
    // Canary was re-exported upstream. Accept an intact old or new pair, never a mixture.
    auto matches = [&](const ModelFile& f) {
        const fs::path file = folder / f.local_name;
        return fs::is_regular_file(fs::symlink_status(file, ec)) && fs::file_size(file, ec) == f.bytes &&
               (!verify || sha256_hex_file(file) == f.sha256);
    };
    if (std::all_of(m.files.begin(), m.files.end(), matches)) return true;
    return m.spec == "canary:180m-flash" && matches(m.files[0]) && matches(m.files[1]) &&
        matches({"decoder-model.mix.onnx", "", 85218444, "e606b2a5560c1d6f2438c81bca47788ba2a23fa084d2175bb3671d164dc80a2a"}) &&
        matches({"encoder-model.mix.onnx", "", 497039619, "412ba7a5e2c8c4b925ac3a3d7c2447e631c4d19c7908311a0709c3db36eb051f"});
}

int run_transcribe(int argc, char** argv, const std::string& spec) {
    int rate = speech::microphone_rate;
    std::string language;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--language" && i + 1 < argc) language = argv[++i];
        else if (arg == "--rate" && i + 1 < argc) {
            std::string_view raw(argv[++i]);
            auto [ptr, err] = std::from_chars(raw.data(), raw.data() + raw.size(), rate);
            if (err != std::errc{} || ptr != raw.data() + raw.size()) rate = 0;
        } else {
            std::cerr << "转写参数无效。\n";
            return 1;
        }
    }
    if (!speech::supported(spec) || rate < 8000 || rate > 96000) {
        std::cerr << "请指定本地语音模型和有效采样率。\n";
        return 1;
    }
    std::string pcm(static_cast<size_t>(rate) * 2 * speech::max_seconds + 1, '\0');
    std::cin.read(pcm.data(), static_cast<std::streamsize>(pcm.size()));
    pcm.resize(static_cast<size_t>(std::cin.gcount()));
    auto result = speech::transcribe(spec, pcm, rate, language);
    auto out = json::Value::object();
    if (!result.error.empty()) out["error"] = result.error;
    else {
        out["text"] = result.text;
        out["stop"] = result.stop;
    }
    std::cout << json::dump(out) << "\n";
    return result.error.empty() ? 0 : 1;
}

static volatile std::sig_atomic_t g_cancelled = 0;
static void on_sigterm(int) { g_cancelled = 1; }

}  // namespace

bool is_local_model(std::string_view spec) {
    for (const auto& model : speech_models()) if (model.spec == spec) return true;
    return false;
}

std::string alternate_local_model(std::string_view exclude) {
    const auto root = speech_models_root();
    // As in the existing client, try one already installed model in catalog order.
    // The inference path still verifies its hashes before opening a session.
    for (const auto& model : speech_models()) {
        if (model.spec != exclude && model_installed(model, root)) return model.spec;
    }
    return {};
}

fs::path model_folder(std::string_view spec, bool verify_hashes) {
    const auto root = speech_models_root();
    for (const auto& model : speech_models()) {
        if (model.spec != spec) continue;
        if (!model_installed(model, root, verify_hashes)) {
            throw speech::Error("本地语音模型未安装或校验失败，请在「设置 → 语音」重新安装。");
        }
        return root / model.folder;
    }
    throw speech::Error("不支持该本地语音模型。");
}

int run_update(int argc, char** argv) {
    std::string action = "check";
    std::string current = "1.3.23";
    for (int i = 0; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "check" || a == "download") action = a;
        else if (a == "--current" && i + 1 < argc) current = argv[++i];
    }
    // Independent signed builds without a remote release signing key report `no_key` cleanly.
    ecu::json::Value out = ecu::json::Value::object();
    out["status"] = "no_key";
    out["current"] = current;
    out["message"] = "当前独立构建版暂不连接远端自动更新，请使用本机发布目录替换安装。";
    std::cout << ecu::json::dump(out) << "\n" << std::flush;
    (void)action;
    return 0;
}

int run_speech_model(int argc, char** argv) {
    std::string action = (argc > 0) ? argv[0] : "status";
    std::string spec = (argc > 1) ? argv[1] : "";
    const fs::path root = speech_models_root();

    if (action == "transcribe") return run_transcribe(argc, argv, spec);
    if (action == "status") {
        bool rt = speech::runtime_available();
        if (!rt) {
            std::cout << "needs-runtime\n" << std::flush;
        }
        for (const auto& m : speech_models()) {
            bool ok = rt && model_installed(m, root);
            std::cout << m.spec << " " << (ok ? "ready" : "missing") << "\n" << std::flush;
        }
        return 0;
    }

    const LocalSpeechSpec* target_spec = nullptr;
    for (const auto& m : speech_models()) {
        if (m.spec == spec) {
            target_spec = &m;
            break;
        }
    }
    if (!target_spec) {
        std::cout << "error 未知的语音模型规格：" << spec << "\n" << std::flush;
        return 1;
    }

    std::error_code ec;
    fs::path folder = root / target_spec->folder;
    if (action == "remove") {
        fs::remove_all(folder, ec);
        if (ec && fs::exists(folder, ec)) {
            std::cout << "error 无法删除语音模型目录：" << ec.message() << "\n" << std::flush;
            return 1;
        }
        std::cout << "missing\n" << std::flush;
        return 0;
    }

    if (action == "install") {
        std::signal(SIGTERM, on_sigterm);
        if (!speech::runtime_available()) {
            std::cout << "error 未检测到本地语音推理运行时（onnxruntime）\n" << std::flush;
            return 1;
        }
        if (model_installed(*target_spec, root, true)) {
            std::cout << "progress 1.00\nready\n" << std::flush;
            return 0;
        }
        if (fs::is_symlink(fs::symlink_status(folder, ec))) {
            std::cout << "error 语音模型目录不能为符号链接。\n";
            return 1;
        }
        fs::create_directories(folder, ec);
        if (ec) {
            std::cout << "error 无法创建模型目录：" << ec.message() << "\n" << std::flush;
            return 1;
        }

        uint64_t total_bytes = 0;
        for (const auto& f : target_spec->files) total_bytes += f.bytes;
        uint64_t done_bytes = 0;
        int last_pct = -1;

        for (const auto& f : target_spec->files) {
            if (g_cancelled) return 143;
            fs::path dest = folder / f.local_name;
            uint64_t existing_sz = 0;
            if (fs::is_regular_file(fs::symlink_status(dest, ec)) && fs::file_size(dest, ec) == f.bytes &&
                sha256_hex_file(dest, &existing_sz) == f.sha256) {
                done_bytes += f.bytes;
                int pct = total_bytes > 0 ? static_cast<int>((done_bytes * 100) / total_bytes) : 100;
                if (pct > last_pct) {
                    last_pct = pct;
                    char line[64];
                    std::snprintf(line, sizeof(line), "progress %.2f\n", pct / 100.0);
                    std::cout << line << std::flush;
                }
                continue;
            }

            std::string url = "https://huggingface.co/" + target_spec->repo + "/resolve/" +
                              target_spec->revision + "/" + f.remote_path;
#ifdef _WIN32
            fs::path part = folder / (f.local_name + "." + crypto::random_hex(16) + ".part");
#else
            fs::path part = folder / (f.local_name + "." + std::to_string(arc4random()) +
                                      "-" + std::to_string(arc4random()) + ".part");
#endif
            std::string dl_err;
            std::atomic<bool> cancel_flag{false};
            long status = ecu::http::download_file(
                url,
                {},
#ifdef _WIN32
                win::utf8(part.native()),
#else
                part.string(),
#endif
                1800.0,
                [&](uint64_t got, uint64_t /*expected*/) {
                    if (g_cancelled) cancel_flag.store(true);
                    uint64_t cur = done_bytes + got;
                    int pct = total_bytes > 0 ? static_cast<int>(std::min<uint64_t>(100, (cur * 100) / total_bytes)) : 0;
                    if (pct > last_pct) {
                        last_pct = pct;
                        char line[64];
                        std::snprintf(line, sizeof(line), "progress %.2f\n", pct / 100.0);
                        std::cout << line << std::flush;
                    }
                },
                &cancel_flag,
                &dl_err);
            if (g_cancelled) {
                fs::remove(part, ec);
                return 143;
            }
            if (status < 200 || status >= 300) {
                fs::remove(part, ec);
                std::cout << "error 下载失败（" << (dl_err.empty() ? std::to_string(status) : dl_err) << "）\n" << std::flush;
                return 1;
            }
            uint64_t got_sz = 0;
            std::string got_sha = sha256_hex_file(part, &got_sz);
            if (got_sz != f.bytes || got_sha != f.sha256) {
                fs::remove(part, ec);
                std::cout << "error 下载文件校验失败：" << f.local_name << "\n" << std::flush;
                return 1;
            }
            fs::rename(part, dest, ec);
            if (ec) {
                fs::remove(part, ec);
                std::cout << "error 无法写入模型文件：" << ec.message() << "\n" << std::flush;
                return 1;
            }
            done_bytes += f.bytes;
        }
        std::cout << "ready\n" << std::flush;
        return 0;
    }

    std::cout << "error 不支持的 speech-model 子命令：" << action << "\n" << std::flush;
    return 1;
}

}  // namespace ecu::cli
