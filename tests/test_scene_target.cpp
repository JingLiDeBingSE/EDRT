#include <edrt/scene_target.hpp>

#include "edrt_test.hpp"

namespace {

// A G-buffer binding that can actually be recognized in a frame: a 1920x1080 backbuffer,
// render size 3840x2160 (SSAA 2x), with 4 same-size color targets + depth bound at the same time.
edrt::TargetDesc gbuffer_4_targets() {
    edrt::TargetDesc d;
    d.is_2d = true;
    d.samples = 1;
    d.width = 3840;
    d.height = 2160;
    d.color_targets_same_size = 4;
    d.backbuffer_width = 1920;
    d.backbuffer_height = 1080;
    return d;
}

}  // namespace

EDRT_TEST(scene_rejects_multisampled) {
    edrt::TargetDesc d = gbuffer_4_targets();
    d.samples = 4;
    EDRT_CHECK_TRUE(!edrt::is_scene_depth(d));
}

EDRT_TEST(scene_requires_four_colors) {
    edrt::TargetDesc d = gbuffer_4_targets();
    d.color_targets_same_size = 3;
    EDRT_CHECK_TRUE(!edrt::is_scene_depth(d));
    d.color_targets_same_size = 4;
    EDRT_CHECK_TRUE(edrt::is_scene_depth(d));
}

EDRT_TEST(scene_requires_matching_aspect) {
    edrt::TargetDesc d = gbuffer_4_targets();
    d.height = 1200;  // 3.2 vs 1.78, about 80% off
    EDRT_CHECK_TRUE(!edrt::is_scene_depth(d));
    d.height = 2160;  // 16:9, matches the backbuffer
    EDRT_CHECK_TRUE(edrt::is_scene_depth(d));
}

EDRT_TEST(scene_rejects_cube_or_3d) {
    edrt::TargetDesc d = gbuffer_4_targets();
    d.is_2d = false;  // cube / 3D textures are not scene depth
    EDRT_CHECK_TRUE(!edrt::is_scene_depth(d));
}

EDRT_TEST(scene_accepts_ssaa_render_size) {
    // The render size need not equal the backbuffer size; matching aspect ratio is enough
    edrt::TargetDesc d = gbuffer_4_targets();  // 2x
    EDRT_CHECK_TRUE(edrt::is_scene_depth(d));
    d.width = 2560;  // non-integer scale
    d.height = 1440;
    EDRT_CHECK_TRUE(edrt::is_scene_depth(d));
}

EDRT_TEST(scene_allows_unknown_backbuffer) {
    // On the first frame, while the backbuffer size is still unknown, do not reject the only candidate (EDAA lets it through too)
    edrt::TargetDesc d = gbuffer_4_targets();
    d.backbuffer_width = 0;
    d.backbuffer_height = 0;
    EDRT_CHECK_TRUE(edrt::is_scene_depth(d));
}
