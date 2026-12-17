#include <edrt/blur_params.hpp>

#include "edrt_test.hpp"

// The floral criterion is Manhattan distance: skip only when fabs(x) + fabs(y) < 0.5.
EDRT_TEST(blur_skips_below_half_pixel_manhattan) {
    const float velocity[2] = {0.2f, -0.2f};
    const edrt::BlurParams p = edrt::compute_blur_params(velocity);
    EDRT_CHECK_TRUE(p.skip);
}

// Manhattan is 0.6 >= 0.5 but Euclidean is only 0.42: this case pins down "must use Manhattan".
EDRT_TEST(blur_does_not_skip_on_manhattan_above_half) {
    const float velocity[2] = {0.6f, 0.6f};  // *0.5 -> {0.3,0.3}
    const edrt::BlurParams p = edrt::compute_blur_params(velocity);
    EDRT_CHECK_TRUE(!p.skip);
}

EDRT_TEST(blur_five_pixel_motion) {
    const float velocity[2] = {10.0f, 0.0f};  // *0.5 -> 5px
    const edrt::BlurParams p = edrt::compute_blur_params(velocity);
    EDRT_CHECK_TRUE(!p.skip);
    EDRT_CHECK_NEAR(p.taps, 5.0, 1e-6);
    EDRT_CHECK_NEAR(p.stride[0], 1.0, 1e-6);
    EDRT_CHECK_NEAR(p.stride[1], 0.0, 1e-6);
}

EDRT_TEST(blur_stride_is_one_pixel) {
    const float velocity[2] = {0.0f, 32.0f};  // *0.5 -> 16px, taps 16 -> stride 1px
    const edrt::BlurParams p = edrt::compute_blur_params(velocity);
    EDRT_CHECK_NEAR(p.taps, 16.0, 1e-6);
    EDRT_CHECK_NEAR(p.stride[0], 0.0, 1e-6);
    EDRT_CHECK_NEAR(p.stride[1], 1.0, 1e-6);
}

EDRT_TEST(blur_clamps_to_128px_total) {
    // *0.5 -> 200px, over 2*64=128 -> scaled down to 128 overall, taps capped at 64, stride becomes 2px
    const float velocity[2] = {400.0f, 0.0f};
    const edrt::BlurParams p = edrt::compute_blur_params(velocity);
    EDRT_CHECK_NEAR(p.taps, 64.0, 1e-6);
    EDRT_CHECK_NEAR(p.stride[0], 2.0, 1e-3);
    EDRT_CHECK_NEAR(p.stride[1], 0.0, 1e-6);
}

EDRT_TEST(blur_never_more_than_64_taps) {
    const float velocity[2] = {512.0f, 0.0f};
    const edrt::BlurParams p = edrt::compute_blur_params(velocity);
    EDRT_CHECK_NEAR(p.taps, 64.0, 1e-6);
}
