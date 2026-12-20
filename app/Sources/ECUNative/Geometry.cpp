#include "ECUNative.h"

#include <algorithm>
#include <cmath>
#include <numbers>

CGSize ecu_frame_size(CGSize points, double scale, intptr_t max_edge) {
    const auto w = points.width * scale, h = points.height * scale;
    const auto edge = std::max(w, h);
    const auto ratio = edge > max_edge ? max_edge / edge : 1.0;
    return {std::max(1.0, std::round(w * ratio)), std::max(1.0, std::round(h * ratio))};
}

CGPoint ecu_to_global(CGRect display, CGSize frame, CGPoint pixel) {
    auto axis = [](double origin, double length, double count, double index) {
        const double cell = std::clamp(index, 0.0, count - 1.0) + 0.5;
        return std::round((origin + cell * length / count) * 10.0) / 10.0;
    };
    return {axis(display.origin.x, display.size.width, frame.width, pixel.x),
            axis(display.origin.y, display.size.height, frame.height, pixel.y)};
}

bool ecu_to_shot(CGRect display, CGSize frame, CGPoint global, CGPoint *pixel) {
    const auto x = global.x - display.origin.x, y = global.y - display.origin.y;
    if (!(x >= 0 && x < display.size.width && y >= 0 && y < display.size.height)) return false;
    *pixel = {std::trunc(x * frame.width / display.size.width), std::trunc(y * frame.height / display.size.height)};
    return true;
}

CGSize ecu_scale_delta(CGSize display, CGSize frame, CGSize delta) {
    return {delta.width * display.width / frame.width, delta.height * display.height / frame.height};
}

CGPoint ecu_quartz_to_appkit(CGPoint point, double main_height) {
    return {point.x, main_height - point.y};
}

ECUDragTiming ecu_drag_path(CGPoint start, CGPoint end, bool responsive, intptr_t hz, CGPoint *points) {
    const auto dx = end.x - start.x, dy = end.y - start.y;
    const auto distance = std::hypot(dx, dy);
    const intptr_t steps = responsive
        ? static_cast<intptr_t>(std::clamp(std::ceil(distance / 38), 3.0, double(ECUMaxDragSteps))) : 8;
    for (intptr_t i = 1; i <= steps; ++i) {
        const auto t = static_cast<double>(i) / steps;
        points[i - 1] = {start.x + dx * t, start.y + dy * t};
    }
    if (!responsive) return {steps, 50, 12, 0};
    if (hz < 24 || hz > 240) return {steps, 0, 0, 0};
    // Leave one display period and a bounded delivery margin at both ends.
    const intptr_t period = (1000 + hz - 1) / hz;
    const auto hold = period + std::clamp<intptr_t>(period / 2, 4, 8);
    return {steps, hold, 0, hold};
}

intptr_t ecu_scroll_lines(intptr_t delta, intptr_t pixels_per_line) {
    if (delta == 0) return 0;
    const auto lines = -static_cast<intptr_t>(std::round(static_cast<double>(delta) / pixels_per_line));
    return lines != 0 ? lines : (delta > 0 ? -1 : 1);
}

double ecu_flight_duration(double distance, double speed) {
    const auto d = std::max(0.0, distance);
    return std::min(0.72, 0.09 + 0.8 * d / (d + 430)) / speed;
}

double ecu_action_duration(double distance, double speed) {
    return (0.064 + 0.267 * distance / (distance + 235)) / speed;
}

double ecu_arc_lift(double distance) { return std::min(distance * 0.22, 110.0); }

CGPoint ecu_arc_control(CGPoint start, CGPoint end) {
    const auto dx = end.x - start.x, dy = end.y - start.y;
    const auto d = std::max(0.001, std::hypot(dx, dy));
    const auto lift = ecu_arc_lift(d);
    // Pick the normal pointing upward in Quartz coordinates.
    const double sign = dx > 0 || (dx == 0 && dy < 0) ? -1 : 1;
    return {(start.x + end.x) / 2 - sign * (dy / d) * lift,
            (start.y + end.y) / 2 + sign * (dx / d) * lift};
}

double ecu_ease(double u) {
    return u < 0.5 ? 4 * u * u * u : 1 - std::pow(2 - 2 * u, 3) / 2;
}

CGPoint ecu_bezier(CGPoint start, CGPoint control, CGPoint end, double t) {
    const auto a = (1 - t) * (1 - t), b = 2 * (1 - t) * t, c = t * t;
    return {a * start.x + b * control.x + c * end.x, a * start.y + b * control.y + c * end.y};
}

CGPoint ecu_tangent(CGPoint start, CGPoint control, CGPoint end, double t) {
    return {2 * (1 - t) * (control.x - start.x) + 2 * t * (end.x - control.x),
            2 * (1 - t) * (control.y - start.y) + 2 * t * (end.y - control.y)};
}

ECUPose ecu_flight_pose(CGPoint start, CGPoint control, CGPoint end, double progress, double max_tilt) {
    const auto t = ecu_ease(progress);
    const auto tangent = ecu_tangent(start, control, end, t);
    double angle = std::atan2(tangent.y, tangent.x) * 180 / std::numbers::pi + 135;
    if (angle > 180) angle -= 360;
    const double w = std::sin(std::numbers::pi * progress);
    return {ecu_bezier(start, control, end, t), std::clamp(angle * w, -max_tilt, max_tilt), 1 + 0.12 * w};
}

CGPoint ecu_follow_pointer(CGPoint point, CGPoint *velocity, CGPoint target, double dt, double speed, bool reduce) {
    const auto dx = point.x - target.x, dy = point.y - target.y;
    const double distance = std::hypot(dx, dy);
    if (reduce || !(distance > 0.12 && distance < 760)) {
        *velocity = {};
        return target;
    }
    const double w = 25 * std::sqrt(speed) + std::min(11.0, distance / 24);
    const double step = std::clamp(dt, 0.0, 0.09), decay = std::exp(-w * step);
    auto axis = [&](double x, double &v) {
        const double initial = v * x > 0 ? 0 : v;
        const double b = initial + w * x;
        const double value = (x + b * step) * decay;
        const bool crossed = value * x <= 0;
        v = crossed ? 0 : (initial - w * b * step) * decay;
        return crossed ? 0 : value;
    };
    return {target.x + axis(dx, velocity->x), target.y + axis(dy, velocity->y)};
}
