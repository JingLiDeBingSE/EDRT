#pragma once

#include <cstdint>

#include <reshade.hpp>

namespace edrt {

// Per-frame camera snapshot, all from cb1 (register layout in EDAA docs/reverse-engineering.md section 1):
//   view_proj = c270-c273, camera-relative world -> clip, row vectors, w column = camera forward vector
//   position  = c275, camera position
//   rotation  = 3x3 at c229-c231, camera -> world rotation (row-major)
struct CameraFrame {
    float view_proj[16] = {};
    float position[3] = {};
    float rotation[9] = {};
    bool valid = false;
};

struct CameraState {
    CameraFrame current;   // last perspective camera update within this frame
    CameraFrame previous;  // previous frame's final value, the "previous frame matrix" the velocity pass needs
    float near_plane = 0.0f;
    float fov_y_rad = 0.0f;
    float aspect = 0.0f;
    bool decode_valid = false;
    uint64_t buffer = 0;
};

// ReShade event intake: events are registered by the host and forwarded through LogicApi. The implementation
// lives in this module's anonymous namespace; these wrappers only expose it to the logic module's entry layer,
// and the signatures must match the addon_event traits verbatim.
void camera_track_on_map_buffer(reshade::api::device*, reshade::api::resource, uint64_t, uint64_t,
                                reshade::api::map_access, void**);
void camera_track_on_unmap_buffer(reshade::api::device*, reshade::api::resource);
bool camera_track_on_update_buffer(reshade::api::device*, const void*, reshade::api::resource, uint64_t, uint64_t);

// At the end of each frame (present, before passes), pick this frame's main camera: the one with the most scene draws.
void camera_frame_end();

// Called once per scene draw; the count is credited to the candidate associated with the most recent cb1 update.
void camera_count_scene_draw();

const CameraState& camera_state();

}  // namespace edrt
