#include <edrt/scene_target.hpp>

#include <cmath>

namespace edrt {

// Predicate ported from EDAA's frame_tracking (MIT, Copyright (c) 2026 Siegfried Origin).
bool is_scene_depth(const TargetDesc& desc) {
    if (!desc.is_2d || desc.samples > 1) {
        return false;
    }
    if (desc.width <= 0 || desc.height <= 0) {
        return false;
    }
    if (desc.color_targets_same_size < 4) {
        return false;  // not a G-buffer: shadow passes bind empty color slots
    }
    if (desc.backbuffer_width <= 0 || desc.backbuffer_height <= 0) {
        return true;  // backbuffer size not known yet; don't reject the only candidate because of that
    }

    // The scene renders at display size * SSAA, so the aspect matches the backbuffer; sizes need not be equal
    const double aspect = static_cast<double>(desc.width) / static_cast<double>(desc.height);
    const double backbuffer_aspect =
        static_cast<double>(desc.backbuffer_width) / static_cast<double>(desc.backbuffer_height);
    return std::fabs(aspect / backbuffer_aspect - 1.0) < 0.01;
}

}  // namespace edrt
