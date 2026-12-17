#pragma once

#include <edrt/camera.hpp>

namespace edrt {

// Reversed-Z + infinite far plane: ndc 1 = near plane, ndc 0 = infinity (returns +inf).
double view_z_from_ndc(double ndc, double near_plane);

// uv in [0,1] (top-left origin), ndc taken from the scene depth. Returns the view-space position:
// right-handed, -Z forward, z = -view_z.
void view_position(double uv_x, double uv_y, double ndc, const Camera& cam, double out[3]);

// Current view-space point -> previous frame pixel displacement (uv_prev - uv_cur) * {width, height},
// for reverse sampling; when the camera moves right the result points left. Non-finite results
// (sky, invalid matrices) output {0, 0}.
//
// prev_view_proj convention: 16 floats, row-major, row-vector multiplication (clip = (v,1) * M),
// input is the **current frame's view-space** position. ED's cb1 c270-c273 map camera-relative world
// to clip and cannot be fed in directly: the caller must first fold it using the current camera rotation
// (c229-c231) and camera translation (difference of c275 between frames) into "current view space ->
// previous frame clip space". See docs/superpowers/specs and the Ruling for ledger Task 4.
void velocity_px(const double view_pos[3], double uv_x, double uv_y,
                 const float prev_view_proj[16], int width, int height, double out_px[2]);

// Fold "current view space -> previous frame clip space" into a single matrix, fed straight to the shader
// as a constant:
//   out[i][j] = sum_k R[k][i] * prev[k][j]                    (i = 0..2)
//   out[3][j] = prev[3][j] + sum_k delta_pos[k] * prev[k][j]  (constant row)
// R is the camera-to-world rotation (cb1 c229-c231, row-major 3x3), delta_pos = current camera position
// minus previous frame position (c275). View space follows the shader's left-handed +Z-forward convention;
// the matrix and prev are both row-major, row-vector (clip = (v,1) * M).
void velocity_matrix(const float prev_view_proj[16], const float rotation[9],
                     const float delta_pos[3], float out[16]);

// Self-ship mask in the stencil buffer: ED marks its own ship and cockpit with bit 7 (0x80).
// Those pixels should not smear, or the whole dashboard blurs along with the background.
bool is_self_ship_mask(unsigned char stencil);

}  // namespace edrt
