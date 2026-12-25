#include "ecu_safety.hpp"

#include <algorithm>
#include <cctype>
#include <regex>

namespace ecu::safety {
namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::string trim_copy(std::string_view s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    std::string h = to_lower_ascii(haystack);
    std::string n = to_lower_ascii(needle);
    return h.find(n) != std::string::npos;
}

bool has_all(const std::set<std::string>& keys, std::initializer_list<const char*> req) {
    for (const char* k : req) {
        if (!keys.contains(k)) return false;
    }
    return true;
}

bool is_modifier_key(std::string_view k) {
    return k == "control" || k == "option" || k == "shift" || k == "cmd";
}

std::set<std::string> combo_keys(const ecu::commands::ParsedCommand& cmd) {
    std::set<std::string> out;
    if (cmd.verb == "press" || cmd.verb == "hold" || cmd.verb == "release") {
        if (const auto* kv = cmd.args.get("key"); kv && kv->is_string()) {
            out.insert(normalize_reported_key(kv->as_string()));
        }
        if (const auto* combo = cmd.args.get("combo"); combo && combo->is_array()) {
            for (const auto& item : combo->as_array()) {
                if (item.is_string()) out.insert(normalize_reported_key(item.as_string()));
            }
        }
        if (const auto* keys = cmd.args.get("keys"); keys && keys->is_array()) {
            for (const auto& item : keys->as_array()) {
                if (item.is_string()) out.insert(normalize_reported_key(item.as_string()));
            }
        }
    }
    return out;
}

bool is_return_key(const ecu::commands::ParsedCommand& cmd) {
    auto k = combo_keys(cmd);
    if (k.contains("return") || k.contains("enter")) return true;
    if (cmd.verb == "type" || cmd.verb == "el_type") {
        if (const auto* tv = cmd.args.get("text"); tv && tv->is_string()) {
            const auto& t = tv->as_string();
            return t.find('\n') != std::string::npos || t.find('\r') != std::string::npos;
        }
    }
    return false;
}

std::string check_deny_text(std::string_view raw) {
    const std::string low = to_lower_ascii(raw);
    static const std::regex kCurlPipe(
        R"(\b(curl|wget)\b[^|\n;]*\|[^|\n;]*\b(sh|bash|zsh|dash|ksh|fish|python[0-9.]*|perl|ruby|node|eval|source)\b)",
        std::regex::ECMAScript | std::regex::icase);
    static const std::regex kRmRoot(
        R"(\brm\s+-[a-z]*r[a-z]*f[a-z]*\s+(/|~|\$home|\*)|rm\s+-[a-z]*f[a-z]*r[a-z]*\s+(/|~|\$home|\*))",
        std::regex::ECMAScript | std::regex::icase);
    static const std::regex kForkBomb(R"(:\s*\(\s*\)\s*\{\s*:\s*\|\s*:\s*&\s*\}\s*;\s*:)",
                                      std::regex::ECMAScript);
    static const std::regex kMkfs(R"(\b(mkfs(\.[a-z0-9]+)?|diskutil\s+erase(disk|volume))\b)",
                                  std::regex::ECMAScript | std::regex::icase);
    static const std::regex kDdDev(R"(\bdd\s+[^\n]*\bof=/dev/)",
                                   std::regex::ECMAScript | std::regex::icase);
    static const std::regex kChmodRoot(R"(\bchmod\s+-r\s+777\s+/(\s|$))",
                                       std::regex::ECMAScript | std::regex::icase);
    static const std::regex kExCUseNoConfirm(
        R"((^|\s)(--yes-live|--no-confirm|--confirmations(\s+|=)['"]?off\b|--confirm(\s+|=)['"]?yes\b))",
        std::regex::ECMAScript | std::regex::icase);

    if (std::regex_search(low, kCurlPipe)) return "拒绝执行从网络管道直接运行脚本的命令";
    if (std::regex_search(low, kRmRoot)) return "拒绝执行删除根目录或主目录的危险命令";
    if (std::regex_search(low, kForkBomb)) return "拒绝执行 fork 炸弹命令";
    if (std::regex_search(low, kMkfs)) return "拒绝执行格式化或抹除磁盘命令";
    if (std::regex_search(low, kDdDev)) return "拒绝执行直接写入块设备的危险命令";
    if (std::regex_search(low, kChmodRoot)) return "拒绝执行递归放开根目录权限的命令";
    if (contains_ci(low, "ex_c_use") || contains_ci(low, "ecu-client")) {
        if (std::regex_search(low, kExCUseNoConfirm)) {
            return "拒绝输入绕过安全确认的参数";
        }
    }
    return {};
}

bool has_word_risk(std::string_view text) {
    static const std::regex kRiskEn(
        R"(\b(send(?:s|ing)?|sent|submit(?:s|ting)?|delet(?:e|es|ing|ions?)|remov(?:e|es|ing|al)|eras(?:e|es|ing)|trash(?:es|ing)?|empty(?:ing)?\s+(?:the\s+)?trash|permanently|uninstall(?:s|ing)?|rm\s+-rf|drop\s+table|buy(?:s|ing)?|purchas(?:e|es|ing)|pay(?:s|ing)?|payments?|checkout|transfer(?:s|ring)?|passwords?|passcodes?|passphrases?|credentials?|(?:api|secret|private)\s+keys?|unsubscrib(?:e|es|ing)|sign(?:s|ing)?[\s-]*in|log(?:s|ging)?[\s-]*in)\b)",
        std::regex::ECMAScript | std::regex::icase);
    if (std::regex_search(text.begin(), text.end(), kRiskEn)) return true;

    static const char* const kRiskZh[] = {
        "发送", "删除", "购买", "付款", "支付", "发布", "转账", "提交",
        "登录", "登入", "密码", "退订", "取消订阅", "下单", "移除",
        "清空回收站", "清空废纸篓", "發送", "刪除", "購買", "轉帳", "密碼", "取消訂閱",
    };
    for (const char* w : kRiskZh) {
        if (text.find(w) != std::string_view::npos) return true;
    }
    return false;
}

}  // namespace

std::string normalize_reported_key(std::string_view name) {
    std::string k = to_lower_ascii(trim_copy(name));
    if (k.rfind("mouse", 0) == 0) return "mouse";
    std::string norm = ecu::commands::normalize_key(k);
    if (norm.empty()) norm = k;
    if (norm.rfind("left", 0) == 0 && norm.size() > 4) {
        std::string_view tail(norm.data() + 4, norm.size() - 4);
        if (is_modifier_key(tail)) return std::string(tail);
    }
    if (norm.rfind("right", 0) == 0 && norm.size() > 5) {
        std::string_view tail(norm.data() + 5, norm.size() - 5);
        if (is_modifier_key(tail)) return std::string(tail);
    }
    if (norm == "ctrl") return "control";
    if (norm == "alt" || norm == "opt") return "option";
    if (norm == "win" || norm == "super" || norm == "meta" || norm == "command") return "cmd";
    return norm;
}

bool is_risky_text(std::string_view text) {
    return has_word_risk(text);
}

bool is_back_out_label(std::string_view label) {
    const std::string t = to_lower_ascii(trim_copy(label));
    return t == "cancel" || t == "no" || t == "not now" || t == "close" || t == "back" ||
           t == "dismiss" || t == "never mind" || t == "取消" || t == "关闭" || t == "關閉" ||
           t == "否" || t == "キャンセル" || t == "閉じる" || t == "취소" || t == "닫기";
}

std::string SafetyGate::check_close_combo(const std::set<std::string>& active_keys,
                                          std::string_view platform) {
    if (platform == "windows" || platform == "linux") {
        if (has_all(active_keys, {"option", "f4"}) || has_all(active_keys, {"control", "f4"}) ||
            has_all(active_keys, {"control", "w"}) || has_all(active_keys, {"control", "q"})) {
            return "即将退出应用或关闭窗口/标签页";
        }
    } else {
        if (has_all(active_keys, {"cmd", "q"}) || has_all(active_keys, {"cmd", "w"})) {
            return "即将退出应用或关闭窗口/标签页";
        }
    }
    return {};
}

Verdict SafetyGate::evaluate(const ecu::commands::ParsedCommand& cmd,
                             bool confirmations,
                             const std::set<std::string>& reported_held,
                             std::string_view ax_focus_title,
                             std::string_view platform) const {
    if (!cmd.is_mutating()) {
        return Verdict{"allow", "只读操作", 0.0, "cpp_gate"};
    }

    // 1. Merge currently held keys (gate-tracked + client-reported)
    std::set<std::string> active = held_;
    for (const auto& k : reported_held) active.insert(normalize_reported_key(k));
    const std::set<std::string> own = combo_keys(cmd);
    for (const auto& k : own) active.insert(k);

    const bool is_type = (cmd.verb == "type" || cmd.verb == "el_type");
    std::string typed_text;
    if (is_type) {
        if (const auto* tv = cmd.args.get("text"); tv && tv->is_string()) {
            typed_text = tv->as_string();
        }
        // Hard deny on dangerous shell commands typed directly
        if (std::string deny = check_deny_text(typed_text); !deny.empty()) {
            return Verdict{"deny", deny, 1.0, "cpp_gate"};
        }
    }

    // 2. Check accumulated typed_line when Return/Enter is pressed
    if (is_return_key(cmd) && (!typed_line_.empty() || typed_overflow_)) {
        const std::string combined = typed_line_ + (is_type ? typed_text : "");
        if (std::string deny = check_deny_text(combined); !deny.empty()) {
            return Verdict{"deny", deny + "（整行命令检查）", 1.0, "cpp_gate"};
        }
        if (typed_overflow_) {
            if (confirmations) {
                return Verdict{"confirm", "输入行超过安全检查长度上限", 0.75, "cpp_gate"};
            }
            return Verdict{"allow", "输入行超长（已关闭操作前确认）", 0.75, "cpp_gate"};
        }
    }

    // 3. Always-confirm close/quit shortcuts (even when confirmations == false)
    if (cmd.verb == "press" || cmd.verb == "hold") {
        if (std::string closes = check_close_combo(active, platform); !closes.empty()) {
            return Verdict{"confirm", closes, 0.85, "cpp_gate"};
        }
    }

    // 4. Other confirm rules (respect confirmations == false)
    Verdict v{"allow", "", 0.0, "cpp_gate"};
    if (cmd.verb == "press") {
        if (has_all(active, {"cmd", "backspace"}) || has_all(active, {"cmd", "delete"}) ||
            has_all(active, {"shift", "delete"}) || has_all(active, {"cmd", "forwarddelete"}) ||
            has_all(active, {"shift", "forwarddelete"})) {
            v = Verdict{"confirm", "删除快捷键", 0.8, "cpp_gate"};
        } else if (has_all(active, {"cmd", "return"}) || has_all(active, {"cmd", "enter"}) ||
                   (platform == "windows" && (has_all(active, {"control", "return"}) ||
                                              has_all(active, {"control", "enter"})))) {
            v = Verdict{"confirm", "发送/提交快捷键", 0.8, "cpp_gate"};
        } else if ((own.contains("return") || own.contains("enter") || own.contains("space")) &&
                   !ax_focus_title.empty() && !is_back_out_label(ax_focus_title) &&
                   has_word_risk(ax_focus_title)) {
            v = Verdict{"confirm", "当前焦点控件可能执行不可逆操作：" + std::string(ax_focus_title), 0.85, "cpp_gate"};
        }
    } else if (is_type) {
        if (typed_text.find('\n') != std::string::npos || typed_text.find('\r') != std::string::npos) {
            v = Verdict{"confirm", "输入内容包含换行符，可能触发提交或发送", 0.7, "cpp_gate"};
        } else if (has_word_risk(typed_text)) {
            v = Verdict{"confirm", "输入内容涉及敏感或高风险操作关键词", 0.7, "cpp_gate"};
        }
    }

    if (v.action == "confirm" && !confirmations) {
        return Verdict{"allow", v.reason + "（已关闭操作前确认）", v.risk, "cpp_gate"};
    }
    return v;
}

void SafetyGate::record_executed(const ecu::commands::ParsedCommand& cmd,
                                 const std::set<std::string>& reported_held) {
    if (cmd.verb == "hold") {
        for (const auto& k : combo_keys(cmd)) {
            if (is_modifier_key(k) || k == "mouse") held_.insert(k);
        }
    } else if (cmd.verb == "release") {
        for (const auto& k : combo_keys(cmd)) {
            if (k == "all") {
                held_.clear();
                break;
            }
            held_.erase(k);
        }
    }

    // Track typed line across consecutive type calls until Return/Enter clears it
    bool any_mod = false;
    for (const auto& k : held_) {
        if (is_modifier_key(k) && k != "shift") any_mod = true;
    }
    for (const auto& k : reported_held) {
        std::string n = normalize_reported_key(k);
        if (is_modifier_key(n) && n != "shift") any_mod = true;
    }

    if (cmd.verb == "type" || cmd.verb == "el_type") {
        if (const auto* tv = cmd.args.get("text"); tv && tv->is_string() && !any_mod) {
            const auto& t = tv->as_string();
            if (t.find('\n') != std::string::npos || t.find('\r') != std::string::npos) {
                typed_line_.clear();
                typed_overflow_ = false;
            } else if (!typed_overflow_) {
                if (typed_line_.size() + t.size() > kTypedLineCap) {
                    typed_overflow_ = true;
                } else {
                    typed_line_.append(t);
                }
            }
        }
    } else if (is_return_key(cmd)) {
        typed_line_.clear();
        typed_overflow_ = false;
    } else if (cmd.verb == "press") {
        auto k = combo_keys(cmd);
        if (k.contains("backspace") || k.contains("delete")) {
            if (!typed_line_.empty() && !typed_overflow_) {
                // Undo a whole UTF-8 scalar. Leaving a truncated trailing
                // byte would corrupt the accumulated line passed to the gate.
                size_t start = typed_line_.size() - 1;
                while (start > 0 && (static_cast<unsigned char>(typed_line_[start]) & 0xc0u) == 0x80u) --start;
                typed_line_.erase(start);
            }
        }
    }
}

void SafetyGate::reset() {
    held_.clear();
    typed_line_.clear();
    typed_overflow_ = false;
}

ecu::json::Value decide_local(const ecu::json::Value& questions) {
    using ecu::json::Value;
    Value out = Value::array();
    if (!questions.is_array()) return out;
    for (const auto& q : questions.as_array()) {
        if (!q.is_object()) continue;
        Value ans = Value::object();
        const std::string qid = q.get("id") ? q.get("id")->as_string_or("") : "";
        const std::string kind = q.get("kind") ? q.get("kind")->as_string_or("predicate") : "predicate";
        const std::string text = q.get("question")
                                     ? q.get("question")->as_string_or("")
                                     : (q.get("text") ? q.get("text")->as_string_or("") : "");
        const bool risky = is_risky_text(text) && !is_back_out_label(text);
        if (!qid.empty()) ans["id"] = qid;
        ans["backend"] = "cpp_local";
        if (kind == "score") {
            ans["value"] = risky ? 0.85 : 0.1;
            ans["reason"] = risky ? "命中本地高风险关键词规则" : "未命中高风险关键词";
        } else if (kind == "choice") {
            std::string chosen;
            if (const auto* opts = q.get("choices"); opts && opts->is_array() && !opts->as_array().empty()) {
                chosen = opts->as_array()[0].as_string_or("");
            } else if (const auto* opts2 = q.get("options"); opts2 && opts2->is_array() && !opts2->as_array().empty()) {
                chosen = opts2->as_array()[0].as_string_or("");
            }
            ans["value"] = chosen;
            ans["reason"] = "本地规则引擎默认选择（无云端模型）";
        } else {
            ans["value"] = risky;
            ans["reason"] = risky ? "命中本地高风险关键词规则" : "未命中高风险关键词";
        }
        out.as_array().push_back(std::move(ans));
    }
    return out;
}

}  // namespace ecu::safety
