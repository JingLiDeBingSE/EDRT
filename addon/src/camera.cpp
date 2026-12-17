#include <edrt/camera.hpp>

#include <cmath>

namespace edrt {

namespace {

constexpr float kEpsilon = 1e-6f;
constexpr double kRadToDeg = 57.29577951308232;

bool near_zero(float value) { return std::fabs(value) < kEpsilon; }

}  // namespace

// Predicate ported from EDAA's decode_camera (MIT, Copyright (c) 2026 Siegfried Origin).
Camera decode_camera(const float matrix[16]) {
    Camera camera;

    const float* row3 = matrix + 12;

    // c273 = (0, 0, near, 0) is reversed-Z infinite perspective; c273 = (0, 0, z, 1) is orthographic projection.
    if (!near_zero(row3[0]) || !near_zero(row3[1])) {
        return camera;
    }
    if (std::fabs(row3[3] - 1.0f) < kEpsilon) {
        return camera;  // orthographic (sun cascaded shadows, etc.)
    }
    if (!near_zero(row3[3]) || row3[2] <= 0.0f) {
        return camera;
    }

    float len_x = 0.0f;
    float len_y = 0.0f;
    float len_w = 0.0f;
    for (int row = 0; row < 3; ++row) {
        const float* r = matrix + row * 4;
        len_x += r[0] * r[0];
        len_y += r[1] * r[1];
        len_w += r[3] * r[3];
    }

    const float sx = std::sqrt(len_x);
    const float sy = std::sqrt(len_y);
    const float w_length = std::sqrt(len_w);

    if (sx <= 0.0f || sy <= 0.0f || std::fabs(w_length - 1.0f) > 1e-3f) {
        return camera;  // not rotation * projection
    }

    camera.valid = true;
    camera.near_plane = row3[2];
    camera.fov_y_rad = 2.0 * std::atan(1.0 / static_cast<double>(sy));
    camera.aspect = static_cast<double>(sy) / static_cast<double>(sx);
    return camera;
}

int find_camera_register(const float* floats, unsigned int float_count, float screen_aspect) {
    // Must match the tolerance used by the official predicate in camera_track, otherwise there would be a
    // silent failure where "the scan picks it, but adoption is rejected by the same predicate". The measured
    // conclusion in the handover doc is to relax it to 5%.
    constexpr double kMaxAspectError = 0.05;

    int best_register = -1;
    double best_error = kMaxAspectError;
    for (unsigned int i = 0; i + 16 <= float_count; i += 4) {
        const Camera camera = decode_camera(floats + i);
        if (!camera.valid) {
            continue;
        }
        double error = 0.0;
        if (screen_aspect > 0.0f) {
            error = std::fabs(camera.aspect / static_cast<double>(screen_aspect) - 1.0);
        }
        if (error <= kMaxAspectError && (best_register < 0 || error < best_error)) {
            best_register = static_cast<int>(i / 4);
            best_error = error;
        }
    }
    return best_register;
}

}  // namespace edrt
