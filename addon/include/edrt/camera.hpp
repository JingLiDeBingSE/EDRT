#pragma once

namespace edrt {

// Decode camera parameters from ED's view-projection matrix (cb1 c270-c273, 16 floats, row-major).
// The predicate is ported from EDAA (MIT, Copyright (c) 2026 Siegfried Origin):
//   row3 (c273) must be (0, 0, near, 0) -- the signature of reversed-Z with an infinite far plane;
//   row3.w == 1 is treated as orthographic and rejected outright;
//   the x/y column lengths give sx/sy, and the w column length must be 1 (rotation * projection).
struct Camera {
    bool valid = false;
    double near_plane = 0.0;  // 0.025 in ship, 0.0675 on foot
    double fov_y_rad = 0.0;
    double aspect = 0.0;      // sy / sx, i.e. width / height
};

Camera decode_camera(const float matrix[16]);

// After a game update the camera may have moved within cb1. Step through the whole float block in float4
// strides and return the register index most likely to be the main camera (decodes to a perspective camera
// with the aspect closest to screen_aspect); return -1 if none is found.
// When screen_aspect <= 0, do not filter by aspect.
int find_camera_register(const float* floats, unsigned int float_count, float screen_aspect);

}  // namespace edrt
