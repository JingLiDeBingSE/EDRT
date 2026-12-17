#include <edrt/velocity.hpp>

#include <cmath>

namespace edrt {

namespace {

bool finite3(double a, double b, double c) {
    return std::isfinite(a) && std::isfinite(b) && std::isfinite(c);
}

void clear(double out[2]) {
    out[0] = 0.0;
    out[1] = 0.0;
}

}  // namespace

double view_z_from_ndc(double ndc, double near_plane) {
    return near_plane / ndc;
}

void view_position(double uv_x, double uv_y, double ndc, const Camera& cam, double out[3]) {
    const double view_z = view_z_from_ndc(ndc, cam.near_plane);
    const double tan_half = std::tan(cam.fov_y_rad * 0.5);

    out[0] = (2.0 * uv_x - 1.0) * tan_half * cam.aspect * view_z;
    out[1] = (1.0 - 2.0 * uv_y) * tan_half * view_z;
    out[2] = -view_z;
}

void velocity_px(const double view_pos[3], double uv_x, double uv_y,
                 const float prev_view_proj[16], int width, int height, double out_px[2]) {
    clear(out_px);

    const double* v = view_pos;
    if (!finite3(v[0], v[1], v[2])) {
        return;  // sky: depth 0 -> viewZ is infinitely far
    }

    // Row vector: clip.j = x*M[0][j] + y*M[1][j] + z*M[2][j] + 1*M[3][j]
    const float* m = prev_view_proj;
    const double clip_x = v[0] * m[0] + v[1] * m[4] + v[2] * m[8] + m[12];
    const double clip_y = v[0] * m[1] + v[1] * m[5] + v[2] * m[9] + m[13];
    const double clip_w = v[0] * m[3] + v[1] * m[7] + v[2] * m[11] + m[15];

    if (!finite3(clip_x, clip_y, clip_w) || std::fabs(clip_w) < 1e-12) {
        return;  // all-zero matrix / point lies on the previous frame's camera plane
    }

    const double ndc_x = clip_x / clip_w;
    const double ndc_y = clip_y / clip_w;
    const double uv_prev_x = 0.5 * ndc_x + 0.5;
    const double uv_prev_y = 0.5 - 0.5 * ndc_y;

    const double px = (uv_prev_x - uv_x) * static_cast<double>(width);
    const double py = (uv_prev_y - uv_y) * static_cast<double>(height);
    if (!std::isfinite(px) || !std::isfinite(py)) {
        return;
    }

    out_px[0] = px;
    out_px[1] = py;
}

void velocity_matrix(const float prev_view_proj[16], const float rotation[9],
                     const float delta_pos[3], float out[16]) {
    for (int col = 0; col < 4; ++col) {
        // First three rows: R^T * prev, rotating camera-relative world directions back to view space by the current camera rotation
        for (int row = 0; row < 3; ++row) {
            out[row * 4 + col] = rotation[0 * 3 + row] * prev_view_proj[0 * 4 + col] +
                                 rotation[1 * 3 + row] * prev_view_proj[1 * 4 + col] +
                                 rotation[2 * 3 + row] * prev_view_proj[2 * 4 + col];
        }

        // Constant row: the previous frame matrix's translation term + this column's contribution from camera displacement
        out[12 + col] = prev_view_proj[12 + col] +
                        delta_pos[0] * prev_view_proj[0 * 4 + col] +
                        delta_pos[1] * prev_view_proj[1 * 4 + col] +
                        delta_pos[2] * prev_view_proj[2 * 4 + col];
    }
}

bool is_self_ship_mask(unsigned char stencil) { return (stencil & 0x80u) != 0; }

}  // namespace edrt

