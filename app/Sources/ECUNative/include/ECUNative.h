#pragma once

#include <CoreGraphics/CGGeometry.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ECUGridColumns = 256, ECUGridRows = 160, ECUMaxDragSteps = 12 };

// All coordinates are Quartz points unless explicitly given in frame pixels.
bool ecu_sample_grid(const void *pixels, intptr_t width, intptr_t height, intptr_t stride, uint8_t *grid);
bool ecu_grid_change(const uint8_t *before, const uint8_t *after, intptr_t count, intptr_t threshold,
                     intptr_t width, intptr_t height, CGRect *out);
CGSize ecu_frame_size(CGSize points, double scale, intptr_t max_edge);
CGPoint ecu_to_global(CGRect display, CGSize frame, CGPoint pixel);
bool ecu_to_shot(CGRect display, CGSize frame, CGPoint global, CGPoint *pixel);
CGSize ecu_scale_delta(CGSize display, CGSize frame, CGSize delta);
CGPoint ecu_quartz_to_appkit(CGPoint point, double main_height);

typedef struct {
    intptr_t count;
    intptr_t before_ms;
    intptr_t step_ms;
    intptr_t after_ms;
} ECUDragTiming;

// points has space for ECUMaxDragSteps samples. Last sample is the endpoint.
ECUDragTiming ecu_drag_path(CGPoint start, CGPoint end, bool responsive, intptr_t hz, CGPoint *points);
intptr_t ecu_scroll_lines(intptr_t delta, intptr_t pixels_per_line);

double ecu_flight_duration(double distance, double speed);
double ecu_action_duration(double distance, double speed);
double ecu_arc_lift(double distance);
CGPoint ecu_arc_control(CGPoint start, CGPoint end);
double ecu_ease(double progress);
CGPoint ecu_bezier(CGPoint start, CGPoint control, CGPoint end, double t);
CGPoint ecu_tangent(CGPoint start, CGPoint control, CGPoint end, double t);
typedef struct { CGPoint point; double tilt; double scale; } ECUPose;
ECUPose ecu_flight_pose(CGPoint start, CGPoint control, CGPoint end, double progress, double max_tilt);
CGPoint ecu_follow_pointer(CGPoint point, CGPoint *velocity, CGPoint target, double dt, double speed, bool reduce);

#ifdef __cplusplus
}
#endif
