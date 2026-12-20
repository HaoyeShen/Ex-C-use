#include "ecu_point.hpp"

#include "ecu_commands.hpp"

#include <chrono>
#include <sstream>

namespace ecu::point {

bool validate_dexter_url(const std::string& url, std::string& error_out) {
    if (url.rfind("ws://", 0) != 0 && url.rfind("wss://", 0) != 0) {
        error_out = "dexter-server 地址必须以 ws:// 或 wss:// 开头";
        return false;
    }
    auto scheme_end = url.find("://") + 3;
    auto path_pos = url.find('/', scheme_end);
    std::string authority = (path_pos == std::string::npos) ? url.substr(scheme_end) : url.substr(scheme_end, path_pos - scheme_end);
    if (authority.find('@') != std::string::npos) {
        error_out = "dexter-server URL 不得携带用户名或密码，请使用 EX_C_USE_DEXTER_KEY";
        return false;
    }
    std::string path = (path_pos == std::string::npos) ? "" : url.substr(path_pos);
    if (path != "/ws") {
        error_out = "dexter-server 仅支持 /ws 路径";
        return false;
    }
    return true;
}

PointResult execute_point(const PointRequest& req,
                          const ecu::planner::FrameSnapshot& frame,
                          const std::function<bool(const std::string& line, std::string& reply_out)>& execute_line,
                          const std::atomic<bool>& cancelled) {
    auto t0 = std::chrono::steady_clock::now();
    PointResult res;
    if (req.instruction.empty()) {
        res.status = "error";
        res.detail = "指针操作缺少指令内容";
        return res;
    }
    if (!req.dexter_url.empty()) {
        std::string url_err;
        if (!validate_dexter_url(req.dexter_url, url_err)) {
            res.status = "error";
            res.detail = url_err;
            return res;
        }
    }

    auto spec = ecu::planner::resolve_provider(req.provider_spec.empty() ? "fake:point" : req.provider_spec);
    if (spec.is_external()) {
        res.status = "error";
        res.detail = "当前处于外部 MCP 模式，未配置内置模型用于定位指针。";
        return res;
    }

    std::string sys =
        "You are Ex C-use pointer grounding lane. Screen is " + std::to_string(frame.width) + "x" +
        std::to_string(frame.height) + " px. Output ONLY concrete single-step Ex C-use pointer commands "
        "(click X Y, double X Y, right X Y, move X Y, drag X1 Y1 X2 Y2, scroll X Y DX DY). No prose.";
    ecu::json::Value msgs = ecu::json::Value::array();
    ecu::json::Value umsg = ecu::json::Value::object();
    umsg["role"] = "user";
    umsg["content"] = "Locate and execute ONLY this short pointer action: " + req.instruction;
    msgs.as_array().push_back(std::move(umsg));

    std::vector<std::string> candidate_lines;
    std::string err = ecu::planner::stream_model_turn(
        spec,
        sys,
        msgs,
        frame,
        [&](const std::string& line) {
            if (cancelled.load()) return false;
            auto parsed = ecu::commands::parse_line(line);
            if (!parsed || std::holds_alternative<ecu::commands::ParseError>(*parsed)) return true;
            const auto& pcmd = std::get<ecu::commands::ParsedCommand>(*parsed);
            if (pcmd.verb == "click" || pcmd.verb == "double" || pcmd.verb == "triple" ||
                pcmd.verb == "right" || pcmd.verb == "move" || pcmd.verb == "drag" ||
                pcmd.verb == "scroll" || pcmd.verb == "down" || pcmd.verb == "up" ||
                pcmd.verb == "el_press" || pcmd.verb == "el_point") {
                candidate_lines.push_back(line);
                if (candidate_lines.size() >= 4) return false;
            }
            return true;
        },
        cancelled,
        nullptr);

    if (cancelled.load()) {
        res.status = "stopped";
        res.detail = "指针操作已停止";
    } else if (!err.empty() && candidate_lines.empty()) {
        res.status = "error";
        res.detail = err;
    } else if (candidate_lines.empty()) {
        res.status = "error";
        res.detail = "未能从画面定位目标坐标";
    } else {
        for (const auto& line : candidate_lines) {
            if (cancelled.load()) {
                res.status = "stopped";
                break;
            }
            std::string reply;
            bool ok = execute_line ? execute_line(line, reply) : false;
            res.lines.push_back(line);
            if (!ok) {
                res.status = "error";
                res.detail = reply.empty() ? "执行指针命令失败" : reply;
                break;
            }
        }
        if (res.status.empty()) {
            res.status = "done";
            res.detail = "已完成指针动作";
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    res.elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return res;
}

}  // namespace ecu::point
