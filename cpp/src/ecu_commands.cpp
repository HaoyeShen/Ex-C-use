#include "ecu_commands.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <unordered_map>
#include <unordered_set>

namespace ecu::commands {
namespace {

constexpr int kMaxWaitMs = 10'000;
constexpr int kMinCopyPx = 8;
constexpr size_t kMaxTypeChars = 2'000;
constexpr size_t kMaxPointChars = 200;
constexpr size_t kMaxOpenChars = 200;
constexpr size_t kMaxLabelChars = 120;
constexpr int kMaxElementId = 100'000;

std::string to_lower(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

std::string strip_prefix_decorations(std::string_view raw) {
    std::string_view s = trim(raw);
    if (s.empty()) return {};
    if (s.starts_with("```")) return {};
    // Strip markdown bullet markers or numbered list prefixes ("- ", "* ", "1. ", "2) ")
    while (s.starts_with("- ") || s.starts_with("* ") || s.starts_with("> ")) {
        s.remove_prefix(2);
        s = trim(s);
    }
    size_t i = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
    if (i > 0 && i < s.size() && (s[i] == '.' || s[i] == ')')) {
        if (i + 1 < s.size() && std::isspace(static_cast<unsigned char>(s[i + 1]))) {
            s = trim(s.substr(i + 1));
        }
    }
    // Strip wrapping backticks
    if (s.size() >= 2 && s.front() == '`' && s.back() == '`') {
        s = trim(s.substr(1, s.size() - 2));
    }
    return std::string(s);
}

std::string_view canonical_verb(std::string_view lower_verb) {
    static const std::unordered_map<std::string_view, std::string_view> kAliases = {
        {"doubleclick", "double"},
        {"double_click", "double"},
        {"dblclick", "double"},
        {"rightclick", "click"},
        {"right_click", "click"},
        {"mouse_move", "move"},
        {"hover", "move"},
        {"key", "press"},
        {"hotkey", "press"},
        {"keypress", "press"},
        {"sleep", "wait"},
        {"finish", "done"},
        {"write", "type"},
    };
    auto it = kAliases.find(lower_verb);
    return it != kAliases.end() ? it->second : lower_verb;
}

bool is_known_verb(std::string_view v) {
    static const std::unordered_set<std::string_view> kVerbs = {
        "move", "click", "double", "drag", "scroll", "type", "press",
        "hold", "release", "wait", "inspect", "say", "done", "task",
        "note", "point", "focus", "open", "ink", "copy", "circle",
        "arrow", "highlight", "clear", "box", "ellipse", "line",
        "stroke", "step", "label", "card", "text", "pen", "marker",
        "erase", "answer"
    };
    return kVerbs.contains(v);
}

std::optional<int64_t> parse_int(std::string_view tok) {
    tok = trim(tok);
    if (tok.empty()) return std::nullopt;
    int64_t val = 0;
    auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
    if (ec == std::errc() && ptr == tok.data() + tok.size()) return val;
    return std::nullopt;
}

std::vector<std::string> split_args(std::string_view rest) {
    std::vector<std::string> out;
    rest = trim(rest);
    if (rest.starts_with('(') && rest.ends_with(')') && rest.size() >= 2) {
        rest = rest.substr(1, rest.size() - 2);
    }
    std::string cur;
    for (unsigned char c : rest) {
        if (std::isspace(c) || c == ',') {
            if (!cur.empty()) {
                out.push_back(std::move(cur));
                cur.clear();
            }
        } else {
            cur.push_back(static_cast<char>(c));
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::optional<std::pair<std::string, std::string_view>> parse_quoted(std::string_view s) {
    s = trim(s);
    if (s.empty()) return std::nullopt;
    char quote = '\0';
    size_t skip = 1;
    if (s.front() == '"' || s.front() == '\'') {
        quote = s.front();
    } else if (s.starts_with("\xE2\x80\x9C")) {  // UTF-8 left double smart quote
        quote = '"';
        skip = 3;
    } else {
        return std::nullopt;
    }
    std::string out;
    size_t i = skip;
    while (i < s.size()) {
        if (quote == '"' && s.substr(i).starts_with("\xE2\x80\x9D")) {  // right double smart quote
            return std::make_pair(std::move(out), trim(s.substr(i + 3)));
        }
        const char c = s[i++];
        if (c == quote) {
            return std::make_pair(std::move(out), trim(s.substr(i)));
        }
        if (c == '\\' && i < s.size()) {
            const char esc = s[i++];
            switch (esc) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                case '\\': out.push_back('\\'); break;
                case '"': out.push_back('"'); break;
                case '\'': out.push_back('\''); break;
                default: out.push_back(esc); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return std::nullopt;
}

std::optional<std::pair<int64_t, std::string_view>> parse_element_id(std::string_view rest) {
    rest = trim(rest);
    if (!rest.starts_with('#')) return std::nullopt;
    size_t i = 1;
    while (i < rest.size() && std::isdigit(static_cast<unsigned char>(rest[i]))) ++i;
    if (i == 1 || i > 7) return std::nullopt;
    auto id = parse_int(rest.substr(1, i - 1));
    if (!id || *id < 0 || *id > kMaxElementId) return std::nullopt;
    return std::make_pair(*id, trim(rest.substr(i)));
}

ParseResult make_err(std::string_view msg, std::string_view raw) {
    return ParseError{std::string(msg), std::string(raw)};
}

}  // namespace

bool ParsedCommand::is_mutating() const {
    static const std::unordered_set<std::string_view> kMutating = {
        "click", "double", "drag", "type", "press", "hold", "scroll",
        "open", "copy", "el_press", "el_type", "el_focus"
    };
    return kMutating.contains(verb);
}

bool ParsedCommand::is_guide_safe() const {
    static const std::unordered_set<std::string_view> kSafe = {
        "say", "done", "note", "task", "wait", "inspect", "point_at", "el_point",
        "circle", "arrow", "highlight", "clear", "box", "ellipse", "line",
        "stroke", "step", "label", "card", "text", "pen", "marker", "erase", "answer"
    };
    return kSafe.contains(verb);
}

bool ParsedCommand::is_coord_verb() const {
    static const std::unordered_set<std::string_view> kCoord = {
        "move", "click", "double", "drag", "scroll", "inspect",
        "point_at", "circle", "arrow", "highlight", "copy"
    };
    return kCoord.contains(verb);
}

bool ParsedCommand::is_element_ref() const {
    return verb == "el_press" || verb == "el_type" || verb == "el_focus" || verb == "el_point";
}

std::string normalize_key(std::string_view raw) {
    const std::string k = to_lower(trim(raw));
    static const std::unordered_map<std::string_view, std::string_view> kMap = {
        {"ctrl", "control"}, {"lctrl", "control"}, {"control", "control"},
        {"rctrl", "rightcontrol"}, {"rightctrl", "rightcontrol"},
        {"alt", "option"}, {"opt", "option"}, {"option", "option"},
        {"ralt", "rightoption"}, {"rightalt", "rightoption"},
        {"win", "cmd"}, {"super", "cmd"}, {"meta", "cmd"}, {"command", "cmd"}, {"cmd", "cmd"},
        {"rwin", "rightcmd"}, {"rcmd", "rightcmd"}, {"rightcommand", "rightcmd"},
        {"⌘", "cmd"}, {"⌃", "control"}, {"ctl", "control"}, {"⌥", "option"}, {"⇧", "shift"},
        {"esc", "escape"}, {"del", "forwarddelete"}, {"bs", "delete"}, {"bksp", "delete"},
        {"backspace", "delete"}, {"退格", "delete"}, {"退格键", "delete"},
        {"空格", "space"}, {"空格键", "space"}, {"制表", "tab"}, {"制表键", "tab"},
        {"退出键", "escape"},
        {"enter", "return"}, {"ret", "return"}, {"↩", "return"}, {"↩︎", "return"},
        {"↩️", "return"}, {"⏎", "return"}, {"回车", "return"}, {"回车键", "return"},
        {"pgup", "pageup"}, {"pgdn", "pagedown"}, {"spacebar", "space"},
        {"page_up", "pageup"}, {"page_down", "pagedown"}, {"arrowleft", "left"}, {"arrowright", "right"},
        {"arrowup", "up"}, {"arrowdown", "down"}, {"↑", "up"}, {"↓", "down"}, {"←", "left"}, {"→", "right"},
        {"上方向键", "up"}, {"下方向键", "down"}, {"左方向键", "left"}, {"右方向键", "right"},
        {"minus", "-"}, {"equal", "="}, {"equals", "="}, {"comma", ","}, {"period", "."}, {"slash", "/"},
        {"backslash", "\\"}, {"semicolon", ";"}, {"quote", "'"}, {"backtick", "`"}, {"grave", "`"}, {"plus", "+"},
    };
    auto it = kMap.find(k);
    return std::string(it != kMap.end() ? it->second : k);
}

// Keep the Hub parser in lockstep with ArchiveCore.Keys, including its
// hardware distinction between Backspace and Forward Delete. Unknown key
// names are syntax errors, not actions the model can claim it has executed.
static bool supported_key(std::string_view name) {
    if (name.size() == 1) {
        constexpr std::string_view codes = "abcdefghijklmnopqrstuvwxyz0123456789=+-][';\\,/.`";
        return codes.find(name.front()) != std::string_view::npos;
    }
    static const std::unordered_set<std::string_view> named = {
        "return", "tab", "space", "delete", "escape", "forwarddelete", "home", "end", "pageup", "pagedown",
        "left", "right", "down", "up", "help", "capslock", "f1", "f2", "f3", "f4", "f5", "f6", "f7",
        "f8", "f9", "f10", "f11", "f12", "volumeup", "volumedown", "mute", "cmd", "shift", "option",
        "control", "fn", "rightcmd", "rightshift", "rightoption", "rightcontrol"
    };
    return named.contains(name);
}

std::optional<std::vector<std::string>> parse_combo(std::string_view combo) {
    combo = trim(combo);
    if (combo.empty() || combo == "+") return std::nullopt;
    std::vector<std::string> parts;
    while (true) {
        const bool final_plus = !parts.empty() && combo == "+";
        const auto pos = final_plus ? std::string_view::npos : combo.find('+');
        std::string norm = normalize_key(combo.substr(0, pos));
        if (!supported_key(norm)) return std::nullopt;
        parts.push_back(std::move(norm));
        if (pos == std::string_view::npos) break;
        combo.remove_prefix(pos + 1);
    }
    return parts;
}

std::string quote_string(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (char c : text) {
        switch (c) {
            case '\\': out.append("\\\\"); break;
            case '"': out.append("\\\""); break;
            case '\n': out.append("\\n"); break;
            case '\t': out.append("\\t"); break;
            default: out.push_back(c); break;
        }
    }
    out.push_back('"');
    return out;
}

std::optional<ParseResult> parse_line(std::string_view line) {
    const std::string cleaned = strip_prefix_decorations(line);
    if (cleaned.empty() || cleaned.starts_with('#') || cleaned.starts_with("//")) {
        return std::nullopt;
    }
    std::string_view s = cleaned;
    size_t v_end = 0;
    while (v_end < s.size() && (std::isalpha(static_cast<unsigned char>(s[v_end])) || s[v_end] == '_')) {
        ++v_end;
    }
    if (v_end == 0) return std::nullopt;
    const std::string raw_verb = to_lower(s.substr(0, v_end));
    const std::string_view verb = canonical_verb(raw_verb);
    if (!is_known_verb(verb)) return std::nullopt;

    std::string_view rest = trim(s.substr(v_end));
    if (verb == "ink" && !rest.empty()) {
        return parse_line(rest);
    }

    ParsedCommand cmd;
    cmd.raw = cleaned;
    cmd.verb = std::string(verb);

    // Element reference commands: press #N, click #N, focus #N, type #N "text", point #N ["label"]
    if (auto el = parse_element_id(rest)) {
        const auto [id, tail] = *el;
        if (verb == "press" || verb == "click" || verb == "double") {
            cmd.verb = "el_press";
            cmd.args["n"] = id;
            return ParseResult(std::move(cmd));
        }
        if (verb == "focus") {
            cmd.verb = "el_focus";
            cmd.args["n"] = id;
            return ParseResult(std::move(cmd));
        }
        if (verb == "type") {
            auto q = parse_quoted(tail);
            if (!q) return make_err("type #N requires quoted text", cleaned);
            if (q->first.size() > kMaxTypeChars) return make_err("text too long", cleaned);
            cmd.verb = "el_type";
            cmd.args["n"] = id;
            cmd.args["text"] = q->first;
            return ParseResult(std::move(cmd));
        }
        if (verb == "point") {
            cmd.verb = "el_point";
            cmd.args["n"] = id;
            if (!tail.empty()) {
                auto q = parse_quoted(tail);
                if (q) cmd.args["label"] = q->first.substr(0, kMaxLabelChars);
            }
            return ParseResult(std::move(cmd));
        }
        return make_err("verb does not accept element id", cleaned);
    }

    if (verb == "move") {
        auto toks = split_args(rest);
        if (toks.size() != 2) return make_err("move expects X Y", cleaned);
        auto x = parse_int(toks[0]), y = parse_int(toks[1]);
        if (!x || !y) return make_err("move coordinates must be integers", cleaned);
        cmd.args["x"] = *x;
        cmd.args["y"] = *y;
        return ParseResult(std::move(cmd));
    }

    if (verb == "click" || verb == "double") {
        auto toks = split_args(rest);
        if (toks.size() < 2 || toks.size() > 4) return make_err("click expects X Y [button] [xN]", cleaned);
        auto x = parse_int(toks[0]), y = parse_int(toks[1]);
        if (!x || !y) return make_err("click coordinates must be integers", cleaned);
        cmd.args["x"] = *x;
        cmd.args["y"] = *y;
        std::string button = (raw_verb == "rightclick" || raw_verb == "right_click") ? "right" : "left";
        int64_t count = (verb == "double") ? 2 : 1;
        for (size_t i = 2; i < toks.size(); ++i) {
            std::string t = to_lower(toks[i]);
            if (t == "left" || t == "right" || t == "middle") {
                button = t;
            } else if (t.size() >= 2 && t[0] == 'x') {
                auto c = parse_int(std::string_view(t).substr(1));
                if (!c || *c < 1 || *c > 5) return make_err("invalid click count", cleaned);
                count = *c;
            } else {
                return make_err("unexpected click argument", cleaned);
            }
        }
        cmd.args["button"] = button;
        cmd.args["count"] = count;
        return ParseResult(std::move(cmd));
    }

    if (verb == "drag") {
        auto toks = split_args(rest);
        if (toks.size() != 4) return make_err("drag expects X1 Y1 X2 Y2", cleaned);
        auto x1 = parse_int(toks[0]), y1 = parse_int(toks[1]), x2 = parse_int(toks[2]), y2 = parse_int(toks[3]);
        if (!x1 || !y1 || !x2 || !y2) return make_err("drag coordinates must be integers", cleaned);
        cmd.args["x1"] = *x1;
        cmd.args["y1"] = *y1;
        cmd.args["x2"] = *x2;
        cmd.args["y2"] = *y2;
        return ParseResult(std::move(cmd));
    }

    if (verb == "scroll") {
        auto toks = split_args(rest);
        if (toks.size() != 4) return make_err("scroll expects X Y DX DY", cleaned);
        auto x = parse_int(toks[0]), y = parse_int(toks[1]), dx = parse_int(toks[2]), dy = parse_int(toks[3]);
        if (!x || !y || !dx || !dy) return make_err("scroll arguments must be integers", cleaned);
        cmd.args["x"] = *x;
        cmd.args["y"] = *y;
        cmd.args["dx"] = *dx;
        cmd.args["dy"] = *dy;
        return ParseResult(std::move(cmd));
    }

    if (verb == "inspect" || verb == "copy" || verb == "highlight") {
        auto toks = split_args(rest);
        if (toks.size() != 4) return make_err("rect verb expects X Y W H", cleaned);
        auto x = parse_int(toks[0]), y = parse_int(toks[1]), w = parse_int(toks[2]), h = parse_int(toks[3]);
        if (!x || !y || !w || !h || *w <= 0 || *h <= 0) return make_err("invalid rectangle", cleaned);
        if (verb == "copy" && (*w < kMinCopyPx || *h < kMinCopyPx)) return make_err("copy region too small", cleaned);
        cmd.args["x"] = *x;
        cmd.args["y"] = *y;
        cmd.args["w"] = *w;
        cmd.args["h"] = *h;
        return ParseResult(std::move(cmd));
    }

    if (verb == "wait") {
        auto toks = split_args(rest);
        if (toks.size() != 1) return make_err("wait expects MS", cleaned);
        auto ms = parse_int(toks[0]);
        if (!ms || *ms < 0 || *ms > kMaxWaitMs) return make_err("wait ms must be in 0..10000", cleaned);
        cmd.args["ms"] = *ms;
        return ParseResult(std::move(cmd));
    }

    if (verb == "press" || verb == "hold" || verb == "release") {
        // Only normalize explicit key syntax. Never infer a Return from type,
        // prose, a URL, or an arbitrary quoted key name.
        if (rest.size() > 1 && rest.back() == '\x60') return make_err("请检查按键引号", cleaned);
        if (rest.size() > 1 && rest.front() == '(' && rest.back() == ')')
            rest = trim(rest.substr(1, rest.size() - 2));
    }
    if (verb == "press") {
        for (const auto& [left, right] : {std::pair<std::string_view, std::string_view>{"\"", "\""},
                                         {"'", "'"}, {"“", "”"}, {"‘", "’"}}) {
            if (rest.size() <= left.size() + right.size() || !rest.starts_with(left) || !rest.ends_with(right))
                continue;
            auto key = rest.substr(left.size(), rest.size() - left.size() - right.size());
            if (normalize_key(key) != "return") return make_err("仅支持带引号的回车键", cleaned);
            rest = key;
            break;
        }
        auto keys = parse_combo(rest);
        if (!keys) return make_err("press expects key or combo", cleaned);
        ecu::json::Value::Array arr;
        for (auto& k : *keys) arr.emplace_back(std::move(k));
        cmd.args["keys"] = std::move(arr);
        return ParseResult(std::move(cmd));
    }

    if (verb == "hold" || verb == "release") {
        auto toks = split_args(rest);
        if (toks.empty()) return make_err("hold/release expects key or mouse", cleaned);
        const std::string target = to_lower(toks[0]);
        if (target == "mouse") {
            cmd.verb = (verb == "hold") ? "hold_mouse" : "release_mouse";
            const std::string button = toks.size() >= 2 ? to_lower(toks[1]) : "left";
            if (toks.size() > 2 || (button != "left" && button != "right" && button != "middle"))
                return make_err("请指定一个有效的鼠标按键", cleaned);
            cmd.args["button"] = button;
        } else if (verb == "release" && to_lower(rest) == "all") {
            cmd.args["key"] = "all";
        } else {
            auto keys = parse_combo(rest);
            if (!keys || keys->size() != 1) return make_err("请只指定一个按键", cleaned);
            cmd.args["key"] = keys->front();
        }
        return ParseResult(std::move(cmd));
    }

    if (verb == "type" || verb == "say" || verb == "done" || verb == "note" || verb == "open") {
        auto q = parse_quoted(rest);
        if (!q) return make_err("expected quoted string", cleaned);
        const size_t limit = (verb == "open") ? kMaxOpenChars : kMaxTypeChars;
        if (q->first.size() > limit) return make_err("string exceeds limit", cleaned);
        cmd.args[(verb == "open") ? "target" : "text"] = q->first;
        return ParseResult(std::move(cmd));
    }

    if (verb == "point") {
        if (auto q = parse_quoted(rest)) {
            if (q->first.empty() || q->first.size() > kMaxPointChars) return make_err("invalid point instruction", cleaned);
            cmd.args["instruction"] = q->first;
            return ParseResult(std::move(cmd));
        }
        auto toks = split_args(rest);
        if (toks.size() >= 2) {
            auto x = parse_int(toks[0]), y = parse_int(toks[1]);
            if (x && y) {
                cmd.verb = "point_at";
                cmd.args["x"] = *x;
                cmd.args["y"] = *y;
                return ParseResult(std::move(cmd));
            }
        }
        return make_err("invalid point command", cleaned);
    }

    if (verb == "clear") {
        return ParseResult(std::move(cmd));
    }

    cmd.args["raw"] = std::string(rest);
    return ParseResult(std::move(cmd));
}

}  // namespace ecu::commands
