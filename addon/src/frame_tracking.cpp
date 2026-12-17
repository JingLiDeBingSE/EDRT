#include "frame_tracking.hpp"

#include <cstdio>

#include <edrt/log.hpp>
#include <edrt/scene_target.hpp>
#include <edrt/version.h>
#include "camera_track.hpp"
#include "paths.hpp"

namespace edrt {

namespace {

// shortcut: like camera_track, no locking under the assumption of "render thread only".
constexpr int kMaxCandidates = 8;
constexpr uint64_t kReportFallbackFrames = 120;  // even if recognition fails, submit the scene once after ~2 seconds

SceneTargets g_targets;

int g_bb_width = 0;
int g_bb_height = 0;
uint32_t g_bb_format = 0;
bool g_have_backbuffer = false;

bool g_report_written = false;
bool g_scene_bound = false;
bool g_draws_paused = false;   // our own injected draws are not counted as scene draws
bool g_draws_stopped = false;  // HUD blur already injected this frame: remaining draws no longer count toward the main camera
uint64_t g_frames = 0;

// For the self-check report: depth targets seen by this process (deduplicated, at most 8)
struct Candidate {
    uint64_t view = 0;
    int width = 0;
    int height = 0;
    int samples = 0;
    int colors = 0;
    uint32_t format = 0;
    bool scene = false;
};
Candidate g_candidates[kMaxCandidates];
int g_candidate_count = 0;

// This frame's largest scene candidate (re-selected every frame, so it follows resolution changes)
struct Pending {
    uint64_t depth = 0;
    uint64_t color = 0;
    int width = 0;
    int height = 0;
    uint64_t area = 0;
};
Pending g_pending;

uint32_t bits(reshade::api::format value) { return static_cast<uint32_t>(value); }

void note_candidate(uint64_t view, const reshade::api::resource_desc& desc, int colors, bool scene) {
    if (g_report_written || g_candidate_count >= kMaxCandidates) {
        return;
    }

    for (int i = 0; i < g_candidate_count; ++i) {
        if (g_candidates[i].view == view) {
            return;  // the same depth buffer seen again on later frames is recorded only once
        }
    }

    Candidate& c = g_candidates[g_candidate_count++];
    c.view = view;
    c.width = static_cast<int>(desc.texture.width);
    c.height = static_cast<int>(desc.texture.height);
    c.samples = desc.texture.samples;
    c.colors = colors;
    c.format = bits(desc.texture.format);
    c.scene = scene;
}

// Depth textures are bound only as depth_stencil by default, and no SRV can be created on such a resource
// (tested: both R32_FLOAT / D32_FLOAT fail). Add shader_resource binding to depth textures before creation,
// and the view can be built directly on the game's own depth.
bool on_create_resource(reshade::api::device* device, reshade::api::resource_desc& desc,
                        reshade::api::subresource_data* initial_data, reshade::api::resource_usage initial_state) {
    (void)device;
    (void)initial_data;
    (void)initial_state;

    if (desc.type != reshade::api::resource_type::texture_2d) {
        return false;
    }

    const reshade::api::format format = desc.texture.format;
    const bool depth = format == reshade::api::format::d32_float ||
                       format == reshade::api::format::d32_float_s8_uint ||
                       format == reshade::api::format::d24_unorm_s8_uint ||
                       format == reshade::api::format::d16_unorm_s8_uint;
    if (!depth) {
        return false;
    }

    if ((desc.usage & reshade::api::resource_usage::shader_resource) == reshade::api::resource_usage::undefined) {
        desc.usage |= reshade::api::resource_usage::shader_resource;

        static bool logged = false;
        if (!logged) {
            logged = true;
            edrt_log("EDRT: adding SHADER_RESOURCE to depth textures (fmt %u)", static_cast<unsigned>(format));
        }
    }

    return false;  // don't change resource contents, only the description
}

void on_bind_targets(reshade::api::command_list* cmd_list, uint32_t count,
                     const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv) {
    if (dsv.handle == 0) {
        return;
    }

    reshade::api::device* device = cmd_list->get_device();
    const reshade::api::resource depth = device->get_resource_from_view(dsv);
    const reshade::api::resource_desc depth_desc = device->get_resource_desc(depth);

    g_scene_bound = g_targets.ready && depth.handle == g_targets.depth;

    TargetDesc desc;
    desc.is_2d = depth_desc.type == reshade::api::resource_type::texture_2d;
    desc.samples = depth_desc.texture.samples;
    desc.width = static_cast<int>(depth_desc.texture.width);
    desc.height = static_cast<int>(depth_desc.texture.height);
    desc.backbuffer_width = g_bb_width;
    desc.backbuffer_height = g_bb_height;

    // If any color target is not same-size 2D, it's not a G-buffer (EDAA's is_gbuffer_binding also rejects the whole binding)
    bool only_same_size = true;
    uint64_t color = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (rtvs[i].handle == 0) {
            continue;  // shadow passes bind empty color slots
        }

        const reshade::api::resource rtv = device->get_resource_from_view(rtvs[i]);
        const reshade::api::resource_desc rtv_desc = device->get_resource_desc(rtv);

        if (rtv_desc.type != reshade::api::resource_type::texture_2d ||
            rtv_desc.texture.width != depth_desc.texture.width ||
            rtv_desc.texture.height != depth_desc.texture.height) {
            only_same_size = false;
            continue;
        }

        desc.color_targets_same_size++;
        if (desc.color_targets_same_size == 4) {
            color = rtv.handle;  // RT3 = HDR scene color
        }
    }

    const bool scene = only_same_size && is_scene_depth(desc);
    note_candidate(depth.handle, depth_desc, desc.color_targets_same_size, scene);

    if (!scene) {
        return;
    }

    // Small targets such as reflection probes also match the predicate; take this frame's largest one
    const uint64_t area = static_cast<uint64_t>(desc.width) * static_cast<uint64_t>(desc.height);
    if (area > g_pending.area) {
        g_pending.depth = depth.handle;
        g_pending.color = color;
        g_pending.width = desc.width;
        g_pending.height = desc.height;
        g_pending.area = area;
    }
}

// Scene draw counting: the main camera is selected by "how many scene draws it drew this frame" (EDAA's approach).
// Only draws while scene depth is bound count.
bool on_draw(reshade::api::command_list*, uint32_t, uint32_t, uint32_t, uint32_t) {
    if (!g_draws_paused && !g_draws_stopped && g_scene_bound) {
        camera_count_scene_draw();
    }
    return false;  // do not alter this draw
}

bool on_draw_indexed(reshade::api::command_list*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
    if (!g_draws_paused && !g_draws_stopped && g_scene_bound) {
        camera_count_scene_draw();
    }
    return false;
}
bool config_exists() {    const std::string path = addon_base_path() + "edrt.cfg";

    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fclose(file);
    return true;
}

void write_report() {
    edrt_log("EDRT: self-check — EDRT motion blur %s, ReShade API v%u", EDRT_VERSION_STRING,
             RESHADE_API_VERSION);
    edrt_log("EDRT:   backbuffer %dx%d fmt %u", g_bb_width, g_bb_height, g_bb_format);

    for (int i = 0; i < g_candidate_count; ++i) {
        const Candidate& c = g_candidates[i];
        edrt_log("EDRT:   depth %016llx %dx%d fmt %u samples %d colors %d -> scene=%s",
                 static_cast<unsigned long long>(c.view), c.width, c.height, c.format, c.samples, c.colors,
                 c.scene ? "yes" : "no");
    }

    if (g_targets.ready) {
        edrt_log("EDRT:   chosen %dx%d depth=%016llx color=%016llx", g_targets.width, g_targets.height,
                 static_cast<unsigned long long>(g_targets.depth), static_cast<unsigned long long>(g_targets.color));
    } else {
        edrt_log("EDRT:   chosen: none after %llu frames", static_cast<unsigned long long>(g_frames));
    }

    const CameraState& cam = camera_state();
    edrt_log("EDRT:   camera decode=%s current=%s previous=%s near %.4f fov %.2f deg aspect %.4f buffer %016llx",
             cam.decode_valid ? "yes" : "no", cam.current.valid ? "yes" : "no", cam.previous.valid ? "yes" : "no",
             cam.near_plane, cam.fov_y_rad * 57.29577951308232, cam.aspect,
             static_cast<unsigned long long>(cam.buffer));

    edrt_log("EDRT:   edrt.cfg: %s", config_exists() ? "present" : "absent");
}

}  // namespace

bool frame_tracking_on_create_resource(reshade::api::device* device, reshade::api::resource_desc& desc,
                                       reshade::api::subresource_data* initial_data,
                                       reshade::api::resource_usage initial_state) {
    return on_create_resource(device, desc, initial_data, initial_state);
}

void frame_tracking_on_bind_targets(reshade::api::command_list* cmd_list, uint32_t count,
                                    const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv) {
    on_bind_targets(cmd_list, count, rtvs, dsv);
}

bool frame_tracking_on_draw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                            uint32_t first_vertex, uint32_t first_instance) {
    return on_draw(cmd_list, vertex_count, instance_count, first_vertex, first_instance);
}

bool frame_tracking_on_draw_indexed(reshade::api::command_list* cmd_list, uint32_t index_count,
                                    uint32_t instance_count, uint32_t first_index, int32_t vertex_offset,
                                    uint32_t first_instance) {
    return on_draw_indexed(cmd_list, index_count, instance_count, first_index, vertex_offset, first_instance);
}

const SceneTargets& scene_targets() { return g_targets; }

void frame_tracking_pause_draws(bool pause) { g_draws_paused = pause; }

void frame_tracking_stop_draw_counting() { g_draws_stopped = true; }

bool scene_target_bound() { return g_scene_bound; }

float backbuffer_aspect() {
    if (g_bb_width <= 0 || g_bb_height <= 0) {
        return 0.0f;
    }
    return static_cast<float>(g_bb_width) / static_cast<float>(g_bb_height);
}

void frame_tracking_note_swapchain(reshade::api::swapchain* swapchain) {
    const reshade::api::device* device = swapchain->get_device();
    const reshade::api::resource back_buffer = swapchain->get_back_buffer(0);
    const reshade::api::resource_desc desc = device->get_resource_desc(back_buffer);

    g_bb_width = static_cast<int>(desc.texture.width);
    g_bb_height = static_cast<int>(desc.texture.height);
    g_bb_format = bits(desc.texture.format);
    g_have_backbuffer = true;

    edrt_log("EDRT: swapchain %dx%d fmt %u", g_bb_width, g_bb_height, g_bb_format);
}

void frame_tracking_frame_end() {
    ++g_frames;

    // HUD injection only affects this frame's camera counting; the next frame starts fresh.
    g_draws_stopped = false;

    if (g_pending.depth != 0) {
        const bool changed = !g_targets.ready || g_targets.depth != g_pending.depth ||
                             g_targets.color != g_pending.color || g_targets.width != g_pending.width ||
                             g_targets.height != g_pending.height;

        g_targets.depth = g_pending.depth;
        g_targets.color = g_pending.color;
        g_targets.width = g_pending.width;
        g_targets.height = g_pending.height;
        g_targets.ready = true;

        if (changed) {
            edrt_log("EDRT: scene target %dx%d depth=%016llx color=%016llx", g_targets.width, g_targets.height,
                     static_cast<unsigned long long>(g_targets.depth),
                     static_cast<unsigned long long>(g_targets.color));
        }
    }

    g_pending = Pending{};

    // Get the whole scene once at startup: write when scene targets are recognized, or submit once after 120 frames if not
    if (!g_report_written && g_have_backbuffer && (g_targets.ready || g_frames >= kReportFallbackFrames)) {
        write_report();
        g_report_written = true;
    }
}

}  // namespace edrt
