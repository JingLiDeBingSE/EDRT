#include "camera_track.hpp"

#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include <edrt/camera.hpp>
#include <edrt/log.hpp>
#include <reshade.hpp>

#include "config.hpp"
#include "frame_tracking.hpp"

namespace edrt {

namespace {

// Register indices in cb1. A buffer whose declaration stops before c275, i.e. has fewer than 276 float4s, is definitely not the camera buffer.
constexpr int kRegisterRotation = 229;   // c229-c231: camera -> world rotation (xyz), w is translation
constexpr int kRegisterViewProj = 270;   // c270-c273: viewProj of the current view
constexpr int kRegisterCameraPos = 275;  // c275: camera position
constexpr int kRegisterCount = 276;
constexpr uint64_t kMinCameraBufferSize = kRegisterCount * 16;
constexpr int kMaxCandidates = 16;

// One view candidate: ED renders several views per frame (main camera, reflection probes, small offscreen views...),
// each writing the same set of cb1 registers. The main camera is the one that drew the most scene draws this frame
// (EDAA's approach).
struct Candidate {
    CameraFrame frame;
    double near_plane = 0.0;
    float fov_y_rad = 0.0f;
    float aspect = 0.0f;
    int draws = 0;
};

CameraState g_state;

Candidate g_candidates[kMaxCandidates];
int g_candidate_count = 0;
int g_active = -1;  // candidate corresponding to the most recent cb1 update; subsequent scene draws are credited to it

// shortcut: no locking under the assumption that "ED only updates cb1 on the immediate context". If real
// concurrency is needed (deferred contexts / multithreaded recording), this must become a per-command-list
// private map + a lock.
std::unordered_map<uint64_t, void*> g_mapped;

bool is_camera_buffer(reshade::api::device* device, reshade::api::resource resource) {
    const reshade::api::resource_desc desc = device->get_resource_desc(resource);
    return desc.type == reshade::api::resource_type::buffer &&
           (desc.usage & reshade::api::resource_usage::constant_buffer) !=
               reshade::api::resource_usage::undefined &&
           desc.buffer.size >= kMinCameraBufferSize;
}

int find_candidate(const CameraFrame& frame) {
    for (int i = 0; i < g_candidate_count; ++i) {
        if (std::memcmp(g_candidates[i].frame.view_proj, frame.view_proj, sizeof(frame.view_proj)) == 0 &&
            std::memcmp(g_candidates[i].frame.position, frame.position, sizeof(frame.position)) == 0) {
            return i;
        }
    }
    return -1;
}


// Game updates may shift the camera registers in cb1 as a whole. The shift below applies to rotation /
// view-projection / position together; default 0 (old layout). CameraShift=N in `edrt.cfg` can hot-override it
// without a rebuild or restarting the game.
int g_scan_shift = 0;
int g_scan_attempts = 0;
bool g_scan_started = false;
std::chrono::steady_clock::time_point g_last_scan_at{};
int g_last_logged_shift = 0x7fffffff;

// Matches find_camera_register in camera.cpp: 5% is the largest aspect deviation we measured as tolerable.
constexpr float kAspectTolerance = 0.05f;

int effective_shift() {
    const Config& c = config();
    return c.camera_shift_set ? c.camera_shift : g_scan_shift;
}

// Scan the whole buffer to find the main camera's register offsets. This way, if a patch moves the registers,
// we can find them again on our own.
void scan_camera_offsets(const float* regs, uint32_t floats) {
    const int reg = find_camera_register(regs, floats, backbuffer_aspect());
    if (reg < 0) {
        edrt_log("EDRT: cb scan found no perspective matrix in %u floats", floats);
        return;
    }
    const Camera cam = decode_camera(regs + reg * 4);
    g_scan_shift = reg - kRegisterViewProj;
    // shortcut: position/rotation are shifted by the same delta, assuming the patch inserts registers before
    // c229. If inserted between c229 and c270, rotation would be read from the wrong place -- the velocity
    // direction would then be obviously wrong, but there would not be silent missing output; scan the rotation
    // offset separately at that point, do not assume this is right.
    edrt_log("EDRT: cb scan viewProj c%d near=%.4f fov=%.2f aspect=%.4f -> shift %d (pos c%d, rotation c%d); "
             "override with CameraShift= in edrt.cfg",
             reg, cam.near_plane, cam.fov_y_rad * 57.29577951308232, cam.aspect, g_scan_shift,
             kRegisterCameraPos + g_scan_shift, kRegisterRotation + g_scan_shift);
}

void process_registers(uint64_t resource, const float* regs, uint32_t floats) {
    int shift = effective_shift();
    if (shift != g_last_logged_shift) {
        g_last_logged_shift = shift;
        edrt_log("EDRT: camera register shift = %d (viewProj c%d, pos c%d, rotation c%d)", shift,
                 kRegisterViewProj + shift, kRegisterCameraPos + shift, kRegisterRotation + shift);
    }

    Camera camera = decode_camera(regs + (kRegisterViewProj + shift) * 4);
    // Retry on wall-clock time rather than call count: the camera buffer updates every frame in menus, so
    // counting calls would burn through the retries within a dozen seconds and stop scanning when you actually
    // enter the cockpit.
    const auto now = std::chrono::steady_clock::now();
    const bool scan_due =
        !g_scan_started ||
        (g_scan_attempts < 40 && (now - g_last_scan_at) >= std::chrono::seconds(15));
    if (!camera.valid && scan_due && floats >= static_cast<uint32_t>(kRegisterViewProj + 4)) {
        g_scan_started = true;
        g_last_scan_at = now;
        ++g_scan_attempts;
        scan_camera_offsets(regs, floats);
        shift = effective_shift();
        camera = decode_camera(regs + (kRegisterViewProj + shift) * 4);
    }

    if (!camera.valid) {
        return;  // orthographic (shadow cascades) / all zeros (main menu): keep the previous frame's values unchanged
    }

    // Small offscreen views (near 1 cm, fov 9.5 deg, aspect 0.97) also update this set of registers; the main
    // camera always renders at the screen's aspect ratio, so filter by that first. The rest are selected by
    // draw count.
    const float screen_aspect = backbuffer_aspect();
    if (screen_aspect > 0.0f &&
        std::fabs(static_cast<float>(camera.aspect) / screen_aspect - 1.0f) > kAspectTolerance) {
        return;
    }

    CameraFrame frame;
    std::memcpy(frame.view_proj, regs + (kRegisterViewProj + shift) * 4, sizeof(frame.view_proj));
    std::memcpy(frame.position, regs + (kRegisterCameraPos + shift) * 4, sizeof(frame.position));
    for (int row = 0; row < 3; ++row) {
        std::memcpy(frame.rotation + row * 3, regs + (kRegisterRotation + shift + row) * 4, sizeof(float) * 3);
    }
    frame.valid = true;

    int index = find_candidate(frame);
    if (index < 0) {
        if (g_candidate_count >= kMaxCandidates) {
            return;  // candidates are full: no new ones this frame
        }
        index = g_candidate_count++;
        g_candidates[index] = Candidate{};
    }

    Candidate& candidate = g_candidates[index];
    candidate.frame = frame;
    candidate.near_plane = camera.near_plane;
    candidate.fov_y_rad = static_cast<float>(camera.fov_y_rad);
    candidate.aspect = static_cast<float>(camera.aspect);
    g_active = index;

    if (g_state.buffer != resource) {
        g_state.buffer = resource;
        edrt_log("EDRT: camera constant buffer %016llx (near %.4f m, fov %.2f deg, aspect %.4f)",
                 static_cast<unsigned long long>(resource), camera.near_plane,
                 camera.fov_y_rad * 57.29577951308232, camera.aspect);
    }
}

void on_map_buffer_region(reshade::api::device* device, reshade::api::resource resource, uint64_t offset,
                          uint64_t size, reshade::api::map_access access, void** data) {
    if (data == nullptr || *data == nullptr || access == reshade::api::map_access::read_only) {
        return;
    }
    if (!is_camera_buffer(device, resource)) {
        return;
    }
    if (offset != 0 || (size != UINT64_MAX && size != 0 && size < kMinCameraBufferSize)) {
        return;
    }

    g_mapped[resource.handle] = *data;
}

void on_unmap_buffer_region(reshade::api::device* device, reshade::api::resource resource) {
    const auto it = g_mapped.find(resource.handle);
    if (it == g_mapped.end()) {
        return;
    }

    void* data = it->second;
    g_mapped.erase(it);

    // The event fires before the native Unmap, so this memory is still valid at this point.
    const reshade::api::resource_desc desc = device->get_resource_desc(resource);
    const uint32_t floats = desc.type == reshade::api::resource_type::buffer
                                ? static_cast<uint32_t>(desc.buffer.size / sizeof(float))
                                : 0u;
    process_registers(resource.handle, static_cast<const float*>(data), floats);
}

bool on_update_buffer_region(reshade::api::device* device, const void* data, reshade::api::resource dest,
                             uint64_t dest_offset, uint64_t size) {
    if (data != nullptr && dest_offset == 0 && is_camera_buffer(device, dest)) {
        process_registers(dest.handle, static_cast<const float*>(data), static_cast<uint32_t>(size / sizeof(float)));
    }
    return false;  // do not alter this update
}

}  // namespace

void camera_track_on_map_buffer(reshade::api::device* device, reshade::api::resource resource, uint64_t offset,
                                uint64_t size, reshade::api::map_access access, void** data) {
    on_map_buffer_region(device, resource, offset, size, access, data);
}

void camera_track_on_unmap_buffer(reshade::api::device* device, reshade::api::resource resource) {
    on_unmap_buffer_region(device, resource);
}

bool camera_track_on_update_buffer(reshade::api::device* device, const void* data, reshade::api::resource dest,
                                   uint64_t dest_offset, uint64_t size) {
    return on_update_buffer_region(device, data, dest, dest_offset, size);
}

void camera_count_scene_draw() {
    if (g_active >= 0 && g_active < g_candidate_count) {
        ++g_candidates[g_active].draws;
    }
}

void camera_frame_end() {
    if (g_candidate_count > 0) {
        // The one with the most draws is the main camera; on a tie take the smaller near (main camera near < HUD's 0.1)
        int best = 0;
        for (int i = 1; i < g_candidate_count; ++i) {
            if (g_candidates[i].draws > g_candidates[best].draws ||
                (g_candidates[i].draws == g_candidates[best].draws &&
                 g_candidates[i].near_plane < g_candidates[best].near_plane)) {
                best = i;
            }
        }

        if (g_candidates[best].draws > 0) {
            g_state.previous = g_state.current;
            g_state.current = g_candidates[best].frame;
            g_state.near_plane = static_cast<float>(g_candidates[best].near_plane);
            g_state.fov_y_rad = g_candidates[best].fov_y_rad;
            g_state.aspect = g_candidates[best].aspect;
            g_state.decode_valid = true;

            // Report the chosen one every 120 frames, to confirm that draw counting really distinguishes the views
            static uint64_t frames = 0;
            if (++frames % 120 == 0) {
                edrt_log("EDRT: camera pick draws=%d near=%.4f fov=%.2f deg (candidates %d)",
                         g_candidates[best].draws, g_candidates[best].near_plane,
                         g_candidates[best].fov_y_rad * 57.29577951308232, g_candidate_count);
            }
        }
    }

    g_candidate_count = 0;
    g_active = -1;
}

const CameraState& camera_state() { return g_state; }

}  // namespace edrt
