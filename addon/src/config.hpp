#pragma once

#include <cstdint>

namespace edrt {

constexpr int kMaxHudHashes = 8;  // maximum number of hashes HudShaderHash recognizes (semicolon-separated)

// Runtime parameters. `edrt.cfg` is re-read when its mtime/size changes, so tuning needs neither a rebuild nor a restart.
struct Config {
    float velocity_scale = 1.0f;
    bool debug_view = true;
    // Blur: BlurTaps is the upper bound on sample count, 0 = turn blur off (output the original image);
    // BlurStrength multiplies velocity once more; 0.5 is roughly a 180-degree shutter. Both are hot-read and
    // take effect as soon as the file changes.
    float blur_taps = 8.0f;
    float blur_strength = 1.0f;
    // The 337 template has no self-ship data, so the cockpit is masked by view-space distance: pixels closer
    // than this distance (meters) get no velocity.
    float cockpit_mask_meters = 3.0f;
    // HUD blur: identify the cockpit HUD by pixel shader hash and inject before its first draw. Off by default;
    // when off, behavior is exactly the same as the Present-only path.
    bool hud_blur = false;
    // HudShaderHash=0x...;0x... (3Dmigoto convention, same as edrt::shader_hash).
    // The default is the ED 337 cockpit HUD pixel shader hash recorded in the design docs.
    uint64_t hud_hashes[kMaxHudHashes] = {0xB4523C39A461FD35ULL};
    int hud_hash_count = 1;
    // Velocity texture resolution (the "Velocity resolution" panel item): half = half the scene (default),
    // full = same size as the scene. Velocity is computed per pixel from scene depth; scaling the texture up
    // to scene size does not change the pixel units of velocity.
    bool velocity_full = false;
    // Diagnostic log: one aggregate line per second listing the registered pixel shader hashes and that
    // second's draw counts. Off by default, hot-read; turn it on only when investigating "why didn't HUD
    // injection trigger".
    bool log_pipelines = false;
    // Game updates may shift the camera registers inside cb1. CameraShift=N manually specifies the overall
    // shift (in registers); if omitted, the auto-scanned value is used.
    int camera_shift = 0;
    bool camera_shift_set = false;
    // DXGI_FORMAT used for the depth SRV. 0 = use the built-in candidate table; a number is tried first
    // (e.g. DepthFormat=21). The depth format is the thing adjusted most often in experiments, so hot-reading
    // avoids restarting the game for it.
    int depth_format = 0;
};

// Called once per frame; does nothing if the file is unchanged.
void config_poll();
const Config& config();

// For panel edits: change the fields in mutable_config() first (effective this frame), then config_save()
// writes them back to edrt.cfg. config_save also refreshes the file stamp, so the next frame's config_poll
// will not re-read the values just written.
Config& mutable_config();
void config_save();

}  // namespace edrt
