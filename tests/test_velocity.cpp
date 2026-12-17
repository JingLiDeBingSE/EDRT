#include <edrt/camera.hpp>
#include <edrt/velocity.hpp>

#include <cmath>

#include "edrt_test.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;

edrt::Camera make_camera(double fov_y_deg, double aspect, double near_plane) {
    edrt::Camera cam;
    cam.valid = true;
    cam.near_plane = near_plane;
    cam.fov_y_rad = fov_y_deg * kPi / 180.0;
    cam.aspect = aspect;
    return cam;
}

// View space -> clip space, row-major, row vectors (clip = (v,1) * M).
// View space is right-handed with -Z forward; reverse Z + infinite far plane gives clip.z = near, clip.w = -z = viewZ.
void make_view_proj(float out[16], const edrt::Camera& cam) {
    for (int i = 0; i < 16; ++i) {
        out[i] = 0.0f;
    }
    const double sy = 1.0 / std::tan(cam.fov_y_rad * 0.5);
    out[0] = static_cast<float>(sy / cam.aspect);   // row0.x: clip.x = sx * x
    out[5] = static_cast<float>(sy);                // row1.y: clip.y = sy * y
    out[11] = -1.0f;                                // row2.w: clip.w = -z
    out[14] = static_cast<float>(cam.near_plane);   // row3.z: constant row, clip.z = near
}

// The same world point stays put while the previous-frame camera is offset by t in view space,
// so the point's previous-frame view-space position is (v - t): subtract t times the first three rows from the constant row.
void shift_prev_matrix(float out[16], const float m[16], double tx, double ty, double tz) {
    const double t[3] = {tx, ty, tz};
    for (int col = 0; col < 4; ++col) {
        out[col] = m[col];
        out[4 + col] = m[4 + col];
        out[8 + col] = m[8 + col];
        out[12 + col] = static_cast<float>(m[12 + col] - tx * m[col] - ty * m[4 + col] -
                                           tz * m[8 + col]);
    }
}

// Row vectors: clip.j = p.x*M[0][j] + p.y*M[1][j] + p.z*M[2][j] + M[3][j]
void transform_point(const float m[16], const double p[3], double out[3]) {
    for (int j = 0; j < 3; ++j) {
        out[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
    }
}

}  // namespace

EDRT_TEST(velocity_matrix_identity_when_static) {
    // Camera at rest (rotation = identity, delta = 0): the folded matrix must be the previous-frame matrix itself
    const edrt::Camera cam = make_camera(56.25, 16.0 / 9.0, 0.025);
    float prev[16];
    make_view_proj(prev, cam);

    const float rotation[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const float delta[3] = {0, 0, 0};
    float folded[16];
    edrt::velocity_matrix(prev, rotation, delta, folded);

    for (int i = 0; i < 16; ++i) {
        EDRT_CHECK_NEAR(folded[i], prev[i], 1e-7);
    }
}

EDRT_TEST(velocity_matrix_matches_direct_transform) {
    // Applied to the current view-space point v, the folded matrix must equal: first move v into camera-relative world (R*v + delta),
    // then project with the previous-frame matrix. That is the whole job of M_vs in the shader; get it wrong and the smear points the wrong way.
    const edrt::Camera cam = make_camera(56.25, 16.0 / 9.0, 0.025);
    float prev[16];
    make_view_proj(prev, cam);

    // 30 deg around Y (camera-to-world rotation, row-major)
    const double angle = 30.0 * kPi / 180.0;
    const float rotation[9] = {static_cast<float>(std::cos(angle)), 0.0f, static_cast<float>(-std::sin(angle)),
                               0.0f, 1.0f, 0.0f,
                               static_cast<float>(std::sin(angle)), 0.0f, static_cast<float>(std::cos(angle))};
    const float delta[3] = {3.5f, -1.25f, 0.75f};

    float folded[16];
    edrt::velocity_matrix(prev, rotation, delta, folded);

    const double v[3] = {0.4, -0.2, 7.5};
    double world[3];
    for (int i = 0; i < 3; ++i) {
        world[i] = rotation[i * 3 + 0] * v[0] + rotation[i * 3 + 1] * v[1] +
                   rotation[i * 3 + 2] * v[2] + delta[i];
    }

    double expected[3];
    transform_point(prev, world, expected);
    double actual[3];
    transform_point(folded, v, actual);

    EDRT_CHECK_NEAR(actual[0], expected[0], 1e-4);
    EDRT_CHECK_NEAR(actual[1], expected[1], 1e-4);
    EDRT_CHECK_NEAR(actual[2], expected[2], 1e-4);
}

EDRT_TEST(view_z_near_plane) {
    // Reverse Z: ndc 1 is the near plane
    EDRT_CHECK_NEAR(edrt::view_z_from_ndc(1.0, 0.025), 0.025, 1e-12);
}

EDRT_TEST(view_z_half) {
    EDRT_CHECK_NEAR(edrt::view_z_from_ndc(0.5, 0.025), 0.05, 1e-12);
}

EDRT_TEST(velocity_zero_when_static) {
    const edrt::Camera cam = make_camera(56.25, 16.0 / 9.0, 0.025);
    float proj[16];
    make_view_proj(proj, cam);

    double v[3];
    edrt::view_position(0.3, 0.7, 0.5, cam, v);

    double px[2];
    edrt::velocity_px(v, 0.3, 0.7, proj, 1920, 1080, px);
    // The matrix is float32: at 1920 px wide the rounding error grows to 4e-4 px, so the tolerance is 1e-3 px
    EDRT_CHECK_NEAR(px[0], 0.0, 1e-3);
    EDRT_CHECK_NEAR(px[1], 0.0, 1e-3);
}

EDRT_TEST(velocity_direction_sign) {
    // Camera moves right by 1 m: the same point was on the left of the frame last frame, so velocity points left (used for reverse sampling)
    const edrt::Camera cam = make_camera(56.25, 16.0 / 9.0, 0.025);
    float proj[16];
    make_view_proj(proj, cam);
    float prev[16];
    shift_prev_matrix(prev, proj, 1.0, 0.0, 0.0);

    const double view_z = 10.0;                        // ndc = near / viewZ
    const double ndc = cam.near_plane / view_z;
    double v[3];
    edrt::view_position(0.5, 0.5, ndc, cam, v);         // screen center

    double px[2];
    edrt::velocity_px(v, 0.5, 0.5, prev, 1920, 1080, px);

    const double sx = 1.0 / std::tan(cam.fov_y_rad * 0.5) / cam.aspect;
    const double expected_x = -0.5 * sx * 1920.0 / view_z;
    EDRT_CHECK_TRUE(px[0] < 0.0);
    EDRT_CHECK_NEAR(px[0], expected_x, 1e-2);
    EDRT_CHECK_NEAR(px[1], 0.0, 1e-6);
}

EDRT_TEST(velocity_nan_guard) {
    // Main menu / galaxy map frame: the previous-frame matrix is all zero, w = 0 -> 0/0, so it must output 0, not NaN
    float zero[16] = {};
    const double v[3] = {0.0, 0.0, -10.0};
    double px[2] = {1.0, 1.0};
    edrt::velocity_px(v, 0.5, 0.5, zero, 1920, 1080, px);
    EDRT_CHECK_TRUE(px[0] == 0.0);
    EDRT_CHECK_TRUE(px[1] == 0.0);
}

EDRT_TEST(velocity_zero_at_infinite_depth) {
    // Sky: depth 0 -> viewZ = +inf -> infinite view-space position, so velocity must be exactly 0
    const edrt::Camera cam = make_camera(56.25, 16.0 / 9.0, 0.025);
    float proj[16];
    make_view_proj(proj, cam);

    double v[3];
    edrt::view_position(0.3, 0.7, 0.0, cam, v);

    double px[2] = {1.0, 1.0};
    edrt::velocity_px(v, 0.3, 0.7, proj, 1920, 1080, px);
    EDRT_CHECK_TRUE(px[0] == 0.0);
    EDRT_CHECK_TRUE(px[1] == 0.0);
}

EDRT_TEST(self_ship_mask_bit) {
    // ED uses stencil bit 7 to mark the player's own ship; 0x80 and 0xFF are self ship, 0x7F is not
    EDRT_CHECK_TRUE(edrt::is_self_ship_mask(0x80));
    EDRT_CHECK_TRUE(!edrt::is_self_ship_mask(0x00));
    EDRT_CHECK_TRUE(edrt::is_self_ship_mask(0xFF));
    EDRT_CHECK_TRUE(!edrt::is_self_ship_mask(0x7F));
}