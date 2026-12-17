#pragma once

#include <cstdint>

#include <reshade.hpp>

namespace edrt {

// The recognized scene targets: depth resource + the 4th same-size true color target (ED's RT3 = HDR scene color).
struct SceneTargets {
    uint64_t depth = 0;
    uint64_t color = 0;
    int width = 0;
    int height = 0;
    bool ready = false;
};

// ReShade event intake: events are registered by the host in DllMain and forwarded one by one through LogicApi.
// The implementation lives in this module's anonymous namespace; the wrappers below only expose it to the logic
// module's entry layer, and signatures must match the addon_event traits verbatim.
bool frame_tracking_on_create_resource(reshade::api::device*, reshade::api::resource_desc&,
                                       reshade::api::subresource_data*, reshade::api::resource_usage);
void frame_tracking_on_bind_targets(reshade::api::command_list*, uint32_t, const reshade::api::resource_view*,
                                    reshade::api::resource_view);
bool frame_tracking_on_draw(reshade::api::command_list*, uint32_t, uint32_t, uint32_t, uint32_t);
bool frame_tracking_on_draw_indexed(reshade::api::command_list*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);

const SceneTargets& scene_targets();

// Whether the currently bound depth target is the recognized scene depth. A cb1 camera update counts as the
// main camera only while scene targets are bound (HUD / hologram / probe also update the same perspective
// registers; measured near is 0.1).
bool scene_target_bound();

// Backbuffer aspect ratio (width/height); returns 0 while unknown. The camera uses it to exclude small offscreen views.
float backbuffer_aspect();

// Our own injected draws must not be counted as scene draws (otherwise the main camera's draw count is polluted
// by us). passes wraps injection before and after; counting is off only during that window.
void frame_tracking_pause_draws(bool pause);

// After a successful HUD injection, the remaining draws this frame (HUD / post-processing) no longer count
// toward the main camera: the camera has already been promoted at the injection point, and the Present side
// should not have it stolen by HUD draws. Auto-reset at end of frame.
void frame_tracking_stop_draw_counting();

// Called when the swapchain is created/recreated: both the self-check report and the aspect predicate need the
// backbuffer size.
void frame_tracking_note_swapchain(reshade::api::swapchain* swapchain);

// Called at the end of each frame (present): promote this frame's largest candidate, log when needed, and write
// the self-check report once on the first complete frame.
void frame_tracking_frame_end();

}  // namespace edrt
