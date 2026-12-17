#include <edrt/blur_params.hpp>

#include <cmath>

namespace edrt {

namespace {

constexpr float kMaxTaps = 64.0f;
constexpr float kMaxLengthPx = 2.0f * kMaxTaps;  // 128px

}  // namespace

BlurParams compute_blur_params(const float velocity_px[2], float shutter) {
    BlurParams params;

    float vx = velocity_px[0] * shutter;
    float vy = velocity_px[1] * shutter;

    // floral's skip predicate is Manhattan distance, not Euclidean distance
    if (std::fabs(vx) + std::fabs(vy) < 0.5f) {
        params.skip = true;
        return params;
    }

    float length = std::sqrt(vx * vx + vy * vy);
    if (length > kMaxLengthPx) {
        const float scale = kMaxLengthPx / length;
        vx *= scale;
        vy *= scale;
        length = kMaxLengthPx;
    }

    float taps = std::ceil(length);
    taps = taps < 1.0f ? 1.0f : taps;
    taps = taps > kMaxTaps ? kMaxTaps : taps;

    params.taps = taps;
    params.stride[0] = vx / taps;
    params.stride[1] = vy / taps;
    return params;
}

}  // namespace edrt
