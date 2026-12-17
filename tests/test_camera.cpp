#include <edrt/camera.hpp>

#include <cmath>

#include "edrt_test.hpp"

namespace {

// Build an ED-style projection matrix (16 row-major floats, matching c270-c273 of cb1):
//   row0 = (sx, 0, 0, 0)
//   row1 = (0, sy, 0, 0)
//   row2 = (0, 0, a, 1)
//   row3 = (0, 0, near, 0)   <- c273, the signature of reverse Z + an infinite far plane
void make_perspective(float out[16], float sx, float sy, float a, float near_plane) {
    for (int i = 0; i < 16; ++i) {
        out[i] = 0.0f;
    }
    out[0] = sx;
    out[5] = sy;
    out[10] = a;
    out[11] = 1.0f;
    out[14] = near_plane;
}

constexpr float kPi = 3.14159265358979323846f;

}  // namespace

EDRT_TEST(camera_standard_perspective) {
    // FOV 56.25 deg, 16:9, near 0.025
    const float vfov_rad = 56.25f * kPi / 180.0f;
    const float sy = 1.0f / std::tan(vfov_rad * 0.5f);
    const float sx = sy / (16.0f / 9.0f);

    float m[16];
    make_perspective(m, sx, sy, 0.0f, 0.025f);

    const edrt::Camera cam = edrt::decode_camera(m);
    EDRT_CHECK_TRUE(cam.valid);
    EDRT_CHECK_NEAR(cam.near_plane, 0.025, 1e-6);
    EDRT_CHECK_NEAR(cam.fov_y_rad, vfov_rad, 1e-3);
    EDRT_CHECK_NEAR(cam.aspect, 16.0 / 9.0, 1e-3);
}

EDRT_TEST(camera_infinite_far_plane) {
    // a = 0 means an infinite far plane; use the on-foot near value 0.0675 to verify near is read from c273.z
    float m[16];
    const float sy = 1.87078f;
    make_perspective(m, sy / 1.7777778f, sy, 0.0f, 0.0675f);

    const edrt::Camera cam = edrt::decode_camera(m);
    EDRT_CHECK_TRUE(cam.valid);
    EDRT_CHECK_NEAR(cam.near_plane, 0.0675, 1e-6);
}

EDRT_TEST(camera_rejects_zero_matrix) {
    // Main menu / galaxy map: those registers in cb1 are all zero
    float m[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = 0.0f;
    }
    const edrt::Camera cam = edrt::decode_camera(m);
    EDRT_CHECK_TRUE(!cam.valid);
}

EDRT_TEST(camera_rejects_orthographic) {
    // Sun cascade shadows: c273 = (0,0,z,1)
    float m[16];
    make_perspective(m, 1.0f, 1.0f, -1.0f, 12.0f);
    m[15] = 1.0f;
    const edrt::Camera cam = edrt::decode_camera(m);
    EDRT_CHECK_TRUE(!cam.valid);
}

EDRT_TEST(camera_rejects_non_rotation_scale) {
    // The w column length is not 1, so this is not rotation * projection
    float m[16];
    make_perspective(m, 1.0f, 1.0f, 0.0f, 0.025f);
    m[11] = 2.0f;
    const edrt::Camera cam = edrt::decode_camera(m);
    EDRT_CHECK_TRUE(!cam.valid);
}

EDRT_TEST(camera_rejects_non_positive_near) {
    // c273.z <= 0 is not a valid camera
    float m[16];
    make_perspective(m, 1.0f, 1.0f, 0.0f, -0.5f);
    const edrt::Camera cam = edrt::decode_camera(m);
    EDRT_CHECK_TRUE(!cam.valid);
}

EDRT_TEST(camera_scan_finds_shifted_matrix) {
    // A game patch moved the camera registers to c7: only those 16 floats in the whole buffer form a perspective matrix
    float floats[20 * 4] = {};
    const float vfov_rad = 60.0f * kPi / 180.0f;
    const float sy = 1.0f / std::tan(vfov_rad * 0.5f);
    make_perspective(floats + 7 * 4, sy / (16.0f / 9.0f), sy, 0.0f, 0.025f);

    EDRT_CHECK_EQ(edrt::find_camera_register(floats, 20 * 4, 16.0f / 9.0f), 7);
}

EDRT_TEST(camera_scan_prefers_matching_aspect) {
    // c3 is a small off-screen view with aspect 1.0 and c12 is the 16:9 main camera, so c12 should win
    float floats[24 * 4] = {};
    const float vfov_rad = 60.0f * kPi / 180.0f;
    const float sy = 1.0f / std::tan(vfov_rad * 0.5f);
    make_perspective(floats + 3 * 4, sy, sy, 0.0f, 0.025f);
    make_perspective(floats + 12 * 4, sy / (16.0f / 9.0f), sy, 0.0f, 0.025f);

    EDRT_CHECK_EQ(edrt::find_camera_register(floats, 24 * 4, 16.0f / 9.0f), 12);
}

EDRT_TEST(camera_scan_reports_none_for_zeros) {
    // Main menu: the whole block is all zeros, so the scan must not invent a position
    float floats[32 * 4] = {};
    EDRT_CHECK_EQ(edrt::find_camera_register(floats, 32 * 4, 16.0f / 9.0f), (uint64_t)-1);
}
