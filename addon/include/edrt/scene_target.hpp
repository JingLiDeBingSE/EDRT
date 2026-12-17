#pragma once

namespace edrt {

// Snapshot summary of one bind_render_targets_and_depth_stencil call. A pure-function predicate with
// no D3D types, so unit tests can run on machines without a GPU.
struct TargetDesc {
    bool is_2d = false;              // depth target is texture_2d (not cube / 3D)
    int samples = 0;                 // multisample count; 1 = no MSAA
    int width = 0, height = 0;       // depth target size (= render size after SSAA)
    int color_targets_same_size = 0; // number of same-size true color targets
    int backbuffer_width = 0, backbuffer_height = 0;  // 0 = not known yet
};

// Predicate ported from EDAA's frame_tracking (MIT, Copyright (c) 2026 Siegfried Origin):
// 2D, no MSAA, at least 4 same-size true color targets bound at once (G-buffer), and the aspect ratio
// within <1% of the backbuffer. "Pick the largest of several candidates" is cross-frame state and not here.
bool is_scene_depth(const TargetDesc& desc);

}  // namespace edrt
