#pragma once

namespace edrt {

// floral's equal-weight box filter parameters. Semantics mirror upstream main.cpp:595-605 and 512-517 verbatim:
//   multiply by the shutter first (default 0.5); skip outright when the Manhattan distance is < 0.5px;
//   when the length exceeds 2*64 = 128px, shorten the whole vector proportionally (not truncate the tail);
//   taps = clamp(ceil(length), 1, 64); stride = vector / taps.
struct BlurParams {
    bool skip = false;
    float taps = 1.0f;
    float stride[2] = {0.0f, 0.0f};
};

BlurParams compute_blur_params(const float velocity_px[2], float shutter = 0.5f);

}  // namespace edrt
