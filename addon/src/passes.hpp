#pragma once

#include <reshade.hpp>

namespace edrt {

// Called on every Present (before frame_tracking_frame_end): with HudBlur=0 it runs the Present-stage
// velocity pass + blur; with HudBlur=1, Present is only the fallback for frames where HUD injection failed.
// In debug view the velocity is drawn back to the backbuffer. Missing scene targets / incomplete camera /
// shader compilation failure all skip directly (fail-open), and each cause logs only once.
void passes_run(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain);

// Release the resources, views, samplers and pipelines we created before the device is destroyed.
void passes_shutdown(reshade::api::device* device);

// ReShade event intake: events are registered by the host and forwarded through LogicApi. The game's own
// pipelines/viewports are recorded here and restored unchanged after the pass; the implementation lives in
// this module's anonymous namespace, and the signatures must match the addon_event traits verbatim.
void passes_on_bind_pipeline(reshade::api::command_list*, reshade::api::pipeline_stage, reshade::api::pipeline);
void passes_on_bind_viewports(reshade::api::command_list*, uint32_t, uint32_t, const reshade::api::viewport*);
void passes_on_bind_targets(reshade::api::command_list*, uint32_t, const reshade::api::resource_view*,
                            reshade::api::resource_view);

// draw / draw_indexed are "Called before"; HUD injection lives here: when the current pixel shader's hash
// matches HudShaderHash, blur is written back to scene color before this draw. Return false = do not
// intercept this draw.
bool passes_on_draw(reshade::api::command_list*, uint32_t, uint32_t, uint32_t, uint32_t);
bool passes_on_draw_indexed(reshade::api::command_list*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);

// Before pipeline creation (addon_event::init_pipeline): register the pixel_shader subobject's hash.
void passes_on_init_pipeline(reshade::api::device*, reshade::api::pipeline_layout, uint32_t,
                             const reshade::api::pipeline_subobject*, reshade::api::pipeline);

// ReShade overlay callback (forwarded by the host's register_overlay("EDRT", ...)): parameter panel + timing display.
void passes_overlay(reshade::api::effect_runtime* runtime);

}  // namespace edrt
