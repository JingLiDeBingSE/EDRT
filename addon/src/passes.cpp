// Velocity pass, debug visualization and floral blur: compile shaders, build pipelines. Injected by default at
// scene end, before the HUD (written back to the game's scene color RT); if any precondition fails, fall back to
// running before Present (writing the backbuffer, fail-open).
//
// State restoration: ReShade 6.8's add-on API has no get_pipeline / get_viewports style queries, so the game's
// own pipelines, viewports and render targets are recorded by listening to bind_* events ourselves and bound
// back unchanged after the pass finishes.

// The panel is drawn in the logic module: ImGui declarations must come in before reshade.hpp for
// reshade_overlay.hpp to expand. The function table is handed over by the host through HostServices and
// installed into this module's imgui_function_table_instance() in logic_init.
#define ImTextureID ImU64
#include <imgui.h>
#include <edrt/imgui_compat.hpp>

#include "passes.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include <d3d11.h>
#include <d3dcompiler.h>

#include <edrt/hash.hpp>
#include <edrt/log.hpp>
#include <edrt/stamp.hpp>
#include <edrt/velocity.hpp>

#include "camera_track.hpp"
#include "config.hpp"
#include "frame_tracking.hpp"
#include "resources.hpp"
#include "paths.hpp"

namespace edrt {

namespace {

namespace api = reshade::api;

// Field-for-field aligned with cbuffer EDRTConstants in edrt_motion.hlsl (112 bytes / 28 32-bit values)
struct MotionConstants {
    float m_vs[16];  // current view space -> previous frame clip space
    float near_plane;
    float tan_half_fov;
    float aspect;
    float velocity_scale;
    float render_width;
    float render_height;
    float debug_view;
    float blur_taps;      // upper bound on sample count; < 1 means blur off
    float blur_strength;  // multiplies the velocity vector once more; 0.5 is roughly a 180 deg shutter
    float cockpit_mask_meters;  // pixels closer than this in view space get no velocity
    float pad0;           // pad to a multiple of 16: 7 registers x 16 bytes
    float pad1;
};
static_assert(sizeof(MotionConstants) == 112, "cbuffer layout must match edrt_motion.hlsl");

constexpr uint32_t kConstantValues = sizeof(MotionConstants) / sizeof(float);
constexpr uint32_t kConstantRegister = 2;  // register(b2) in HLSL
constexpr uint32_t kViewRegister = 0;      // t0..t3
constexpr uint32_t kSamplerRegister = 0;   // s0..s1
constexpr bool kDebugView = true;          // hardcoded until the panel is wired up in Task 11
constexpr float kVelocityScale = 1.0f;

// The stages we care about in the game state (DX11 apps mostly bind one stage at a time)
constexpr int kTrackedStages = 10;
constexpr int kTrackedRtvs = 8;

// Log each cause only once: keys are always string literals, so pointer comparison is enough
constexpr int kMaxLoggedKeys = 8;
const char* g_logged_keys[kMaxLoggedKeys];
int g_logged_count = 0;

bool first_time(const char* key) {
    for (int i = 0; i < g_logged_count; ++i) {
        if (g_logged_keys[i] == key) {
            return false;
        }
    }
    if (g_logged_count < kMaxLoggedKeys) {
        g_logged_keys[g_logged_count++] = key;
    }
    return true;
}

struct GameState {
    api::resource_view rtvs[kTrackedRtvs];
    uint32_t rtv_count = 0;
    api::resource_view dsv;
    api::viewport viewport;
    bool has_viewport = false;
    api::pipeline pipelines[kTrackedStages];
};

constexpr api::pipeline_stage kStages[kTrackedStages] = {
    api::pipeline_stage::vertex_shader,    api::pipeline_stage::hull_shader,
    api::pipeline_stage::domain_shader,    api::pipeline_stage::geometry_shader,
    api::pipeline_stage::pixel_shader,     api::pipeline_stage::input_assembler,
    api::pipeline_stage::stream_output,    api::pipeline_stage::rasterizer,
    api::pipeline_stage::depth_stencil,    api::pipeline_stage::output_merger,
};

GameState g_game_state;
bool g_in_pass = false;  // our own bindings must not be recorded as game state

api::pipeline_layout g_layout;
api::pipeline g_velocity_pipeline;
api::pipeline g_debug_pipeline;
api::pipeline g_blur_pipeline;        // for the present stage: target format = backbuffer
api::pipeline g_scene_blur_pipeline;  // for HUD injection: target format = game scene color, rebuilt per format on demand
api::format g_scene_blur_format = api::format::unknown;
// HUD injection builds its pipeline for the scene color format, so keep this compilation's bytecode; replaced on recompile.
ID3DBlob* g_vs_blob = nullptr;
ID3DBlob* g_ps_blur_blob = nullptr;
api::format g_debug_format = api::format::unknown;
api::sampler g_depth_sampler;
api::sampler g_velocity_sampler;

uint64_t g_stamp_size = 0;
uint64_t g_stamp_mtime = 0;
bool g_build_attempted = false;  // the first compile counts as attempted either way: on failure don't recompile every frame
bool g_force_recompile = false;  // panel's "Recompile HLSL": the next watch_shader ignores the stamp and forces a recompile
std::string g_last_error;
uint64_t g_drawn_frames = 0;

// Runtime debug view toggle: PGUP switches it (cfg holds the initial value). Polled via unhooked key state;
// game keys are not intercepted, only the rising edge flips it.
bool g_debug_view = true;
bool g_debug_view_ready = false;
bool g_cfg_debug_last = false;  // last DebugView value from cfg, to tell whether the file really changed
bool g_pgup_down = false;
bool g_blur_enabled = true;  // PGUP A/B toggle: when off, the blur pass is not run
std::chrono::steady_clock::time_point g_last_present{};
bool g_have_last_present = false;

void poll_hotkey() {
    const bool cfg_debug = config().debug_view;
    if (!g_debug_view_ready) {
        g_debug_view = cfg_debug;
        g_debug_view_ready = true;
        g_cfg_debug_last = cfg_debug;
    } else if (cfg_debug != g_cfg_debug_last) {
        // When the cfg value changes, apply it again; a state toggled by PGUP stays, and is only overridden by "the file content really changed"
        g_cfg_debug_last = cfg_debug;
        g_debug_view = cfg_debug;
        edrt_log("EDRT: debug view %s (cfg)", g_debug_view ? "on" : "off");
    }

    // PGUP directly A/B-toggles the blur effect (a player's intuition: one key switches the effect). The debug
    // view is decided only by cfg's DebugView, so pressing this key doesn't show a gray screen and make you think
    // "the effect broke".
    const bool down = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;  // VK_PRIOR = Page Up
    if (down && !g_pgup_down) {
        g_blur_enabled = !g_blur_enabled;
        edrt_log("EDRT: blur %s (PGUP)", g_blur_enabled ? "on" : "off");
    }
    g_pgup_down = down;
}

gpu::TextureCache g_velocity_texture;
// Each injection path uses its own copy cache: present copies the backbuffer, HUD injection copies the game scene color.
// Kept separate so switching modes doesn't rebuild textures back and forth.
gpu::TextureCache g_backbuffer_copy;
gpu::TextureCache g_scene_color_copy;
gpu::DepthViewCache g_depth_view;
gpu::RenderTargetViewCache g_backbuffer_view;
gpu::RenderTargetViewCache g_scene_color_view;

// Whether blur was already injected before a HUD draw this frame; Present sees this and skips, to avoid blurring the HUD again.
bool g_hud_blur_ran = false;
// Native queue context of the last Present. If command_list's get_native() doesn't give a context during
// draw injection, fall back to this.
void* g_last_queue_native = nullptr;

// pipeline handle -> pixel shader hash (same as 3Dmigoto). The hash can only be computed from shader bytecode
// in init_pipeline -- the device has no interface to look up a shader.
constexpr size_t kMaxPipelineHashes = 16384;
std::unordered_map<uint64_t, uint64_t> g_pipeline_hashes;
bool g_pipeline_map_full_logged = false;
// bind_pipeline is called back after the native PSSetShader, so what's stored here is the PS the next draw actually uses.
uint64_t g_current_ps = 0;
// When HudBlur=1 but no draw matches a configured hash, don't leave the user with "no reaction and no log".
bool g_hud_hash_seen = false;
uint64_t g_hud_hash_miss_frames = 0;

bool pipelines_ready() {
    return g_velocity_pipeline.handle != 0 && g_debug_pipeline.handle != 0 && g_blur_pipeline.handle != 0;
}

void on_bind_pipeline(api::command_list*, api::pipeline_stage stages, api::pipeline pipeline) {
    if (g_in_pass) {
        return;
    }
    const uint32_t bits = static_cast<uint32_t>(stages);
    // Only record single-stage bindings. Binding several stages at once (all_graphics etc.) means this handle
    // is not a single-stage object; forcing it into a single-stage slot would bind a wrong-typed object on
    // restore, so better to keep the previous value.
    if (bits == 0 || (bits & (bits - 1)) != 0) {
        return;
    }
    for (int i = 0; i < kTrackedStages; ++i) {
        if ((bits & static_cast<uint32_t>(kStages[i])) != 0) {
            g_game_state.pipelines[i] = pipeline;
        }
    }
}

void on_bind_viewports(api::command_list*, uint32_t first, uint32_t count, const api::viewport* viewports) {
    if (g_in_pass || first != 0 || count == 0 || viewports == nullptr) {
        return;
    }
    g_game_state.viewport = viewports[0];
    g_game_state.has_viewport = true;
}

void on_bind_targets(api::command_list*, uint32_t count, const api::resource_view* rtvs, api::resource_view dsv) {
    if (g_in_pass) {
        return;
    }
    g_game_state.rtv_count = count < kTrackedRtvs ? count : kTrackedRtvs;
    for (uint32_t i = 0; i < g_game_state.rtv_count; ++i) {
        g_game_state.rtvs[i] = rtvs[i];
    }
    g_game_state.dsv = dsv;
}

void restore_game_state(api::command_list* cmd_list) {
    for (int i = 0; i < kTrackedStages; ++i) {
        if (g_game_state.pipelines[i].handle != 0) {
            cmd_list->bind_pipeline(kStages[i], g_game_state.pipelines[i]);
        }
    }
    if (g_game_state.rtv_count > 0) {
        cmd_list->bind_render_targets_and_depth_stencil(g_game_state.rtv_count, g_game_state.rtvs,
                                                       g_game_state.dsv);
    }
    if (g_game_state.has_viewport) {
        cmd_list->bind_viewports(0, 1, &g_game_state.viewport);
    }
}

std::string shader_path() { return addon_base_path() + "edrt_motion.hlsl"; }

bool file_stamp(const std::string& path, uint64_t& size, uint64_t& mtime) {
    std::error_code ec;
    const uintmax_t bytes = std::filesystem::file_size(path, ec);
    if (ec) {
        return false;
    }
    const auto time = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return false;
    }
    size = static_cast<uint64_t>(bytes);
    mtime = static_cast<uint64_t>(time.time_since_epoch().count());
    return true;
}

bool read_file(const std::string& path, std::vector<char>& out) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    std::fseek(file, 0, SEEK_END);
    const long length = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    if (length <= 0) {
        std::fclose(file);
        return false;
    }
    out.resize(static_cast<size_t>(length));
    const size_t read = std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    return read == out.size();
}

bool compile_entry(const char* source, size_t source_size, const char* entry, const char* target,
                   ID3DBlob** blob, std::string& error) {
    ID3DBlob* errors = nullptr;
    const HRESULT hr = D3DCompile(source, source_size, shader_path().c_str(), nullptr, nullptr, entry, target, 0, 0,
                                  blob, &errors);
    if (SUCCEEDED(hr)) {
        if (errors != nullptr) {
            errors->Release();
        }
        return true;
    }

    if (errors != nullptr) {
        error.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
        errors->Release();
    } else {
        error = "D3DCompile failed";
    }
    return false;
}

api::pipeline create_pass_pipeline(api::device* device, ID3DBlob* vs, ID3DBlob* ps, api::format rtv_format) {
    api::shader_desc vs_desc = {};
    vs_desc.code = vs->GetBufferPointer();
    vs_desc.code_size = vs->GetBufferSize();

    api::shader_desc ps_desc = {};
    ps_desc.code = ps->GetBufferPointer();
    ps_desc.code_size = ps->GetBufferSize();

    // Fullscreen triangle: no culling, no depth test, no depth write, scissor off (the game may have left a smaller scissor rect)
    api::blend_desc blend = {};
    api::rasterizer_desc rasterizer = {};
    rasterizer.cull_mode = api::cull_mode::none;
    rasterizer.scissor_enable = false;
    api::depth_stencil_desc depth = {};
    depth.depth_enable = false;
    depth.depth_write_mask = false;
    api::primitive_topology topology = api::primitive_topology::triangle_list;
    uint32_t sample_count = 1;
    uint32_t viewport_count = 1;

    const api::pipeline_subobject subobjects[] = {
        {api::pipeline_subobject_type::vertex_shader, 1, &vs_desc},
        {api::pipeline_subobject_type::pixel_shader, 1, &ps_desc},
        {api::pipeline_subobject_type::blend_state, 1, &blend},
        {api::pipeline_subobject_type::rasterizer_state, 1, &rasterizer},
        {api::pipeline_subobject_type::depth_stencil_state, 1, &depth},
        {api::pipeline_subobject_type::primitive_topology, 1, &topology},
        {api::pipeline_subobject_type::render_target_formats, 1, &rtv_format},
        {api::pipeline_subobject_type::sample_count, 1, &sample_count},
        {api::pipeline_subobject_type::viewport_count, 1, &viewport_count},
    };

    api::pipeline pipeline = {0};
    if (!device->create_pipeline(g_layout, static_cast<uint32_t>(std::size(subobjects)), subobjects, &pipeline)) {
        return {0};
    }
    return pipeline;
}

// Upper bound on blur sample count (BlurTaps is hot-read, rounded before sending to the shader: samples is both
// the sample count and the divisor, and a fraction would make loop count and average disagree). Returns 0 when
// the PGUP A/B toggle is off.
float blur_taps_now() {
    float taps = g_blur_enabled ? config().blur_taps : 0.0f;
    taps = taps < 0.0f ? 0.0f : (taps > 16.0f ? 16.0f : taps);
    return std::floor(taps);
}

// Both injection paths share one set of constants: camera matrix, cockpit mask, blur parameters. Normalizing to
// 60 fps by the actual frame interval also lives here -- only one path successfully calls it per frame (when
// scene succeeds, Present returns directly).
void fill_constants(MotionConstants& constants, uint32_t width, uint32_t height, float blur_taps) {
    const CameraState& cam = camera_state();
    const float delta[3] = {
        cam.current.position[0] - cam.previous.position[0],
        cam.current.position[1] - cam.previous.position[1],
        cam.current.position[2] - cam.previous.position[2],
    };
    velocity_matrix(cam.previous.view_proj, cam.current.rotation, delta, constants.m_vs);
    constants.near_plane = cam.near_plane;
    constants.tan_half_fov = std::tan(cam.fov_y_rad * 0.5f);
    constants.aspect = cam.aspect;

    // Velocity is "pixel displacement per frame", and the frame rate varies wildly by scene (133 fps docked,
    // drops to 60 in combat). Without normalization the same motion would show clearly shorter smears at high
    // frame rates. Here it's normalized to a 60 fps baseline by the actual frame interval, clamped to 0.25x..4x
    // so that on a hitch the smear doesn't get blown up into full-screen streaks.
    const auto now = std::chrono::steady_clock::now();
    float frame_factor = 1.0f;
    if (g_have_last_present) {
        const float dt = std::chrono::duration<float>(now - g_last_present).count();
        if (dt > 1e-4f) {
            frame_factor = std::clamp(1.0f / (60.0f * dt), 0.25f, 4.0f);
        }
    }
    g_last_present = now;
    g_have_last_present = true;
    constants.velocity_scale = config().velocity_scale * frame_factor;

    constants.render_width = static_cast<float>(width);
    constants.render_height = static_cast<float>(height);
    constants.debug_view = g_debug_view ? 1.0f : 0.0f;
    constants.blur_taps = blur_taps;
    constants.blur_strength = std::clamp(config().blur_strength, 0.0f, 1.0f);  // beyond a 360 deg shutter there is no physical meaning; it only stretches the samples farther and sparser
    constants.cockpit_mask_meters = config().cockpit_mask_meters;
}

// Heartbeat: one line per 120 successful draws, leaving "the pass really is drawing / which camera it uses / how
// far the camera moves per frame" in the log, so acceptance doesn't rely only on eyeballing the picture. Scene
// stage and Present stage share one counter.
void log_heartbeat() {
    ++g_drawn_frames;
    if (g_drawn_frames % 120 != 1) {
        return;
    }

    const CameraState& cam = camera_state();
    const double dx = cam.current.position[0] - cam.previous.position[0];
    const double dy = cam.current.position[1] - cam.previous.position[1];
    const double dz = cam.current.position[2] - cam.previous.position[2];

    edrt_log("EDRT: pass heartbeat #%llu near=%.4f fov=%.2f deg aspect=%.4f camera %.3f m/frame",
             static_cast<unsigned long long>(g_drawn_frames), cam.near_plane,
             cam.fov_y_rad * 57.29577951308232, cam.aspect, std::sqrt(dx * dx + dy * dy + dz * dz));
}

// The HUD injection trigger only gets a command_list. The ReShade API specifies that on the DX11 backend a
// command_list's native object is an ID3D11DeviceContext* (recording state); when unavailable, fall back to
// the last Present's queue context.
ID3D11DeviceContext* native_context_for(api::command_list* cmd_list) {
    auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    if (context == nullptr) {
        context = reinterpret_cast<ID3D11DeviceContext*>(g_last_queue_native);
    }
    return context;
}

// ---- GPU timing ------------------------------------------------------------------------
// Two timestamp queries per pass (start/end), plus one disjoint query to judge whether this set of samples is
// valid. D3D11 timestamps are written with End(); GetData waits for the GPU, so read two frames later without
// blocking. The panel's "effect time" = average of (pass 1 + pass 2) over the last 30 valid samples, in ms.
constexpr int kGpuTimingFrames = 4;   // query sets in flight
constexpr int kGpuTimingWindow = 30;  // averaging window
struct GpuTimingSet {
    ID3D11Query* timestamp[4] = {};  // 0/1 = pass 1 start/end, 2/3 = pass 2 start/end
    ID3D11Query* disjoint = nullptr;
    bool pending = false;  // this set has been recorded but not yet read back
};
GpuTimingSet g_timing_sets[kGpuTimingFrames];
int g_timing_next = 0;  // slot for the next set to write
float g_timing_samples[kGpuTimingWindow] = {};
int g_timing_sample_count = 0;
int g_timing_sample_pos = 0;
bool g_timing_failed = false;  // query creation failed: don't retry, the panel shows n/a

void release_gpu_timing() {
    for (GpuTimingSet& set : g_timing_sets) {
        for (ID3D11Query*& query : set.timestamp) {
            if (query != nullptr) {
                query->Release();
                query = nullptr;
            }
        }
        if (set.disjoint != nullptr) {
            set.disjoint->Release();
            set.disjoint = nullptr;
        }
        set.pending = false;
    }
    g_timing_next = 0;
    g_timing_sample_count = 0;
    g_timing_sample_pos = 0;
    g_timing_failed = false;
}

bool ensure_gpu_timing(ID3D11DeviceContext* context) {
    if (g_timing_failed || context == nullptr) {
        return false;
    }
    if (g_timing_sets[0].disjoint != nullptr) {
        return true;
    }
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    if (device == nullptr) {
        g_timing_failed = true;
        return false;
    }
    bool ok = true;
    for (GpuTimingSet& set : g_timing_sets) {
        D3D11_QUERY_DESC time_desc = {};
        time_desc.Query = D3D11_QUERY_TIMESTAMP;
        D3D11_QUERY_DESC disjoint_desc = {};
        disjoint_desc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        for (int i = 0; i < 4 && ok; ++i) {
            ok = SUCCEEDED(device->CreateQuery(&time_desc, &set.timestamp[i]));
        }
        if (ok) {
            ok = SUCCEEDED(device->CreateQuery(&disjoint_desc, &set.disjoint));
        }
        if (!ok) {
            break;
        }
    }
    device->Release();
    if (!ok) {
        release_gpu_timing();
        g_timing_failed = true;
        edrt_log("EDRT: GPU timing unavailable — cannot create timestamp queries");
        return false;
    }
    return true;
}

// Start recording a frame: disjoint begin + pass 1 start. Returns false if this frame isn't timed.
bool gpu_timing_begin(ID3D11DeviceContext* context) {
    if (!ensure_gpu_timing(context)) {
        return false;
    }
    GpuTimingSet& set = g_timing_sets[g_timing_next];
    set.pending = false;  // if the previous round wasn't read back (discarded), overwrite it directly
    context->Begin(set.disjoint);
    context->End(set.timestamp[0]);
    return true;
}

// index: 1 = pass 1 end, 2 = pass 2 start, 3 = pass 2 end. D3D11_QUERY_TIMESTAMP writes its value with End.
void gpu_timing_mark(ID3D11DeviceContext* context, int index) {
    context->End(g_timing_sets[g_timing_next].timestamp[index]);
}

// Wrap up: disjoint end, mark this set pending read, advance the slot.
void gpu_timing_finish(ID3D11DeviceContext* context) {
    GpuTimingSet& set = g_timing_sets[g_timing_next];
    context->End(set.disjoint);
    set.pending = true;
    g_timing_next = (g_timing_next + 1) % kGpuTimingFrames;
}

// Called once at the start of each frame's Present: read the set from two frames ago; if valid, add to the
// 30-sample window. If unavailable (not finished, disjoint, zero frequency), skip without slowing the CPU.
void gpu_timing_poll(ID3D11DeviceContext* context) {
    if (context == nullptr || g_timing_sets[0].disjoint == nullptr) {
        return;
    }
    const int read_index = (g_timing_next + kGpuTimingFrames - 2) % kGpuTimingFrames;
    GpuTimingSet& set = g_timing_sets[read_index];
    if (!set.pending) {
        return;
    }
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    if (context->GetData(set.disjoint, &disjoint, sizeof(disjoint), 0) != S_OK) {
        return;  // not finished yet, read again next frame
    }
    set.pending = false;
    if (disjoint.Disjoint || disjoint.Frequency == 0) {
        return;
    }
    UINT64 stamps[4] = {};
    for (int i = 0; i < 4; ++i) {
        if (context->GetData(set.timestamp[i], &stamps[i], sizeof(stamps[i]), 0) != S_OK) {
            return;
        }
    }
    if (stamps[1] < stamps[0] || stamps[3] < stamps[2]) {
        return;
    }
    const double ms = static_cast<double>((stamps[1] - stamps[0]) + (stamps[3] - stamps[2])) * 1000.0 /
                      static_cast<double>(disjoint.Frequency);
    g_timing_samples[g_timing_sample_pos] = static_cast<float>(ms);
    g_timing_sample_pos = (g_timing_sample_pos + 1) % kGpuTimingWindow;
    if (g_timing_sample_count < kGpuTimingWindow) {
        ++g_timing_sample_count;
    }
}

bool gpu_timing_average(float& out_ms) {
    if (g_timing_sample_count == 0) {
        return false;
    }
    float sum = 0.0f;
    for (int i = 0; i < g_timing_sample_count; ++i) {
        sum += g_timing_samples[i];
    }
    out_ms = sum / static_cast<float>(g_timing_sample_count);
    return true;
}

// pipeline handle -> pixel shader hash. bind_pipeline only gives the handle; the hash has to be computed from
// shader bytecode in init_pipeline (the device has no interface to look up a shader from a pipeline).
uint64_t pixel_shader_hash(uint64_t handle) {
    if (handle == 0) {
        return 0;
    }
    const auto it = g_pipeline_hashes.find(handle);
    return it != g_pipeline_hashes.end() ? it->second : 0;
}

// Only register the pixel_shader subobject; other stages are irrelevant to us.
void register_pipeline_hash(uint32_t subobject_count, const api::pipeline_subobject* subobjects,
                            api::pipeline pipeline) {
    if (subobjects == nullptr || pipeline.handle == 0) {
        return;
    }
    for (uint32_t i = 0; i < subobject_count; ++i) {
        if (subobjects[i].type != api::pipeline_subobject_type::pixel_shader || subobjects[i].data == nullptr) {
            continue;
        }
        const auto* shaders = static_cast<const api::shader_desc*>(subobjects[i].data);
        for (uint32_t j = 0; j < subobjects[i].count; ++j) {
            if (shaders[j].code == nullptr || shaders[j].code_size == 0) {
                continue;
            }
            if (g_pipeline_hashes.size() >= kMaxPipelineHashes) {
                if (!g_pipeline_map_full_logged) {
                    g_pipeline_map_full_logged = true;
                    edrt_log("EDRT: pipeline hash table full (%zu entries), HUD detection may stop working",
                             g_pipeline_hashes.size());
                }
                return;
            }
            g_pipeline_hashes[pipeline.handle] = shader_hash(shaders[j].code, shaders[j].code_size);
        }
    }
}

// Scene color's format isn't necessarily the backbuffer's (HDR scene color is commonly R11G11B10 / RGBA16F),
// so the blur pipeline used for HUD injection is cached per format separately. When shaders are recompiled,
// build_pipelines invalidates it and it is rebuilt at the next injection.
api::pipeline scene_blur_pipeline(api::device* device, api::format format) {
    if (g_scene_blur_pipeline.handle != 0 && g_scene_blur_format == format) {
        return g_scene_blur_pipeline;
    }
    if (g_vs_blob == nullptr || g_ps_blur_blob == nullptr) {
        return {0};
    }

    if (g_scene_blur_pipeline.handle != 0) {
        device->destroy_pipeline(g_scene_blur_pipeline);
        g_scene_blur_pipeline = {0};
    }
    g_scene_blur_format = api::format::unknown;

    g_scene_blur_pipeline = create_pass_pipeline(device, g_vs_blob, g_ps_blur_blob, format);
    if (g_scene_blur_pipeline.handle == 0) {
        return {0};
    }
    g_scene_blur_format = format;
    return g_scene_blur_pipeline;
}

// Compile and build three pipelines; on failure keep the previous set (fail-open), and report the same error only once.
bool build_pipelines(api::device* device, api::format debug_format) {
    const bool reload = pipelines_ready();

    std::vector<char> source;
    if (!read_file(shader_path(), source)) {
        if (first_time("shader-missing")) {
            edrt_log("EDRT: cannot read %s", shader_path().c_str());
        }
        return false;
    }

    ID3DBlob* vs = nullptr;
    ID3DBlob* ps_velocity = nullptr;
    ID3DBlob* ps_debug = nullptr;
    ID3DBlob* ps_blur = nullptr;
    std::string error;

    bool ok = compile_entry(source.data(), source.size(), "vs_fullscreen", "vs_5_0", &vs, error) &&
              compile_entry(source.data(), source.size(), "ps_velocity", "ps_5_0", &ps_velocity, error) &&
              compile_entry(source.data(), source.size(), "ps_debug", "ps_5_0", &ps_debug, error) &&
              compile_entry(source.data(), source.size(), "ps_blur", "ps_5_0", &ps_blur, error);

    api::pipeline velocity = {0};
    api::pipeline debug = {0};
    api::pipeline blur = {0};
    if (ok) {
        velocity = create_pass_pipeline(device, vs, ps_velocity, api::format::r16g16_float);
        debug = create_pass_pipeline(device, vs, ps_debug, debug_format);
        blur = create_pass_pipeline(device, vs, ps_blur, debug_format);
        ok = velocity.handle != 0 && debug.handle != 0 && blur.handle != 0;
        if (!ok) {
            error = "create_pipeline failed";
        }
    }

    if (ps_velocity != nullptr) {
        ps_velocity->Release();
    }
    if (ps_debug != nullptr) {
        ps_debug->Release();
    }

    if (!ok) {
        if (vs != nullptr) {
            vs->Release();
        }
        if (ps_blur != nullptr) {
            ps_blur->Release();
        }
        if (velocity.handle != 0) {
            device->destroy_pipeline(velocity);
        }
        if (debug.handle != 0) {
            device->destroy_pipeline(debug);
        }
        if (blur.handle != 0) {
            device->destroy_pipeline(blur);
        }
        // Don't repeat the same error text; only a further file change triggers a retry
        if (g_last_error != error) {
            g_last_error = error;
            const std::string first_line = error.substr(0, error.find('\n'));
            edrt_log("EDRT: shader compile failed, keeping the previous pass: %s", first_line.c_str());
        }
        return false;
    }

    // Success: keep this compilation's vs / ps_blur bytecode for rebuilding the scene-color-format blur pipeline
    // on demand; the old bytecode and old scene pipeline are invalidated together.
    if (g_vs_blob != nullptr) {
        g_vs_blob->Release();
    }
    if (g_ps_blur_blob != nullptr) {
        g_ps_blur_blob->Release();
    }
    g_vs_blob = vs;
    g_ps_blur_blob = ps_blur;
    if (g_scene_blur_pipeline.handle != 0) {
        device->destroy_pipeline(g_scene_blur_pipeline);
        g_scene_blur_pipeline = {0};
    }
    g_scene_blur_format = api::format::unknown;

    if (g_velocity_pipeline.handle != 0) {
        device->destroy_pipeline(g_velocity_pipeline);
    }
    if (g_debug_pipeline.handle != 0) {
        device->destroy_pipeline(g_debug_pipeline);
    }
    if (g_blur_pipeline.handle != 0) {
        device->destroy_pipeline(g_blur_pipeline);
    }
    g_velocity_pipeline = velocity;
    g_debug_pipeline = debug;
    g_blur_pipeline = blur;
    g_debug_format = debug_format;
    g_last_error.clear();

    edrt_log(reload ? "EDRT: reloaded edrt_motion.hlsl" : "EDRT: velocity pass compiled");
    return true;
}

// Once per frame: recompile only when the file's size+mtime changed; the first time also goes through here.
void watch_shader(api::device* device, api::format debug_format) {
    const std::string path = shader_path();

    uint64_t size = 0;
    uint64_t mtime = 0;
    if (!file_stamp(path, size, mtime)) {
        if (first_time("shader-stamp")) {
            edrt_log("EDRT: cannot stat %s (shader not deployed?)", path.c_str());
        }
        return;
    }

    const bool changed = shader_stamp_changed(size, mtime, g_stamp_size, g_stamp_mtime);
    const bool format_changed = debug_format != g_debug_format;
    const bool forced = g_force_recompile;
    // After a failure don't retry every frame: recompile only when the file changes, the backbuffer format changes,
    // or the panel's "Recompile" is pressed
    if (!changed && !format_changed && g_build_attempted && !forced) {
        return;
    }
    g_force_recompile = false;

    g_stamp_size = size;
    g_stamp_mtime = mtime;
    g_build_attempted = true;
    build_pipelines(device, debug_format);
}

bool ensure_layout(api::device* device) {
    if (g_layout.handle != 0) {
        return true;
    }

    api::constant_range constants = {};
    constants.dx_register_index = kConstantRegister;
    constants.count = kConstantValues;
    constants.visibility = api::shader_stage::pixel;

    api::descriptor_range views = {};
    views.dx_register_index = kViewRegister;
    views.count = 4;  // depth + velocity texture + stencil (self-ship mask) + scene color copy
    views.visibility = api::shader_stage::pixel;
    views.type = api::descriptor_type::shader_resource_view;

    api::descriptor_range samplers = {};
    samplers.dx_register_index = kSamplerRegister;
    samplers.count = 2;  // point sampling + linear
    samplers.visibility = api::shader_stage::pixel;
    samplers.type = api::descriptor_type::sampler;

    const api::pipeline_layout_param params[3] = {
        api::pipeline_layout_param(constants),
        api::pipeline_layout_param(views),
        api::pipeline_layout_param(samplers),
    };

    if (!device->create_pipeline_layout(3, params, &g_layout)) {
        g_layout = {0};
        if (first_time("layout")) {
            edrt_log("EDRT: velocity pass disabled — create_pipeline_layout failed");
        }
        return false;
    }
    return true;
}

bool ensure_samplers(api::device* device) {
    if (g_depth_sampler.handle != 0 && g_velocity_sampler.handle != 0) {
        return true;
    }

    api::sampler_desc point = {};
    point.filter = api::filter_mode::min_mag_mip_point;
    point.address_u = point.address_v = point.address_w = api::texture_address_mode::clamp;

    api::sampler_desc linear = {};
    linear.filter = api::filter_mode::min_mag_mip_linear;
    linear.address_u = linear.address_v = linear.address_w = api::texture_address_mode::clamp;

    if (!device->create_sampler(point, &g_depth_sampler) ||
        !device->create_sampler(linear, &g_velocity_sampler)) {
        if (first_time("sampler")) {
            edrt_log("EDRT: velocity pass disabled — create_sampler failed");
        }
        return false;
    }
    return true;
}

// Inject before the HUD's first draw: pass 1 computes velocity from the current scene depth, pass 2 writes the
// blurred result back into the game's own scene color RT. The HUD is then drawn over the blurred image and stays
// sharp. If any precondition fails, returns false and this frame falls back to the old Present-stage path
// (fail-open, each cause reported only once).
bool run_hud_blur(api::command_list* cmd_list) {
    if (cmd_list == nullptr) {
        return false;
    }
    api::device* device = cmd_list->get_device();
    if (device == nullptr) {
        return false;
    }

    const SceneTargets& scene = scene_targets();
    if (!scene.ready || scene.depth == 0 || scene.color == 0) {
        if (first_time("hud-no-target")) {
            edrt_log("EDRT: HUD blur idle — scene colour target not identified "
                     "(falling back to the Present path)");
        }
        return false;
    }

    // The scene color/depth handles come from the last Present's recognition result; if the game recreated the
    // targets this frame, the old handles are already invalid. Before using them, confirm they are still bound in
    // the current RTs (these views were just bound by the game, so the handles are definitely valid): this blocks
    // dangling handles and also ensures we really blur this frame's scene color.
    bool color_bound = false;
    for (uint32_t i = 0; i < g_game_state.rtv_count; ++i) {
        if (g_game_state.rtvs[i].handle != 0 &&
            device->get_resource_from_view(g_game_state.rtvs[i]).handle == scene.color) {
            color_bound = true;
            break;
        }
    }
    const bool targets_bound = color_bound && g_game_state.dsv.handle != 0 &&
                               device->get_resource_from_view(g_game_state.dsv).handle == scene.depth;
    if (!targets_bound) {
        if (first_time("hud-target-stale")) {
            edrt_log("EDRT: HUD blur idle — scene targets are not the bound ones (recreated?) "
                     "(falling back to the Present path)");
        }
        return false;
    }

    const api::resource color = {scene.color};
    const api::resource_desc color_desc = device->get_resource_desc(color);
    const uint32_t scene_w = static_cast<uint32_t>(scene.width);
    const uint32_t scene_h = static_cast<uint32_t>(scene.height);
    if (color_desc.type != api::resource_type::texture_2d || color_desc.texture.samples != 1 ||
        color_desc.texture.width != scene_w || color_desc.texture.height != scene_h ||
        color_desc.texture.depth_or_layers != 1 || color_desc.texture.levels > 1) {
        if (first_time("hud-color-desc")) {
            edrt_log("EDRT: HUD blur idle — scene colour %ux%u fmt %u samples %u cannot be copied "
                     "(falling back to the Present path)",
                     color_desc.texture.width, color_desc.texture.height,
                     static_cast<unsigned>(color_desc.texture.format), color_desc.texture.samples);
        }
        return false;
    }

    const CameraState& cam = camera_state();
    if (!cam.decode_valid || !cam.current.valid || !cam.previous.valid || !(cam.near_plane > 0.0f) ||
        !(cam.fov_y_rad > 0.0f) || !(cam.aspect > 0.0f)) {
        if (first_time("hud-camera")) {
            edrt_log("EDRT: HUD blur idle — camera not ready (falling back to the Present path)");
        }
        return false;
    }

    if (!ensure_layout(device) || !ensure_samplers(device)) {
        return false;  // each has already logged one line
    }

    const api::pipeline pipeline = scene_blur_pipeline(device, color_desc.texture.format);
    if (pipeline.handle == 0 || g_velocity_pipeline.handle == 0) {
        if (first_time("hud-pipeline")) {
            edrt_log("EDRT: HUD blur idle — cannot build a blur pipeline for scene colour fmt %u "
                     "(falling back to the Present path)",
                     static_cast<unsigned>(color_desc.texture.format));
        }
        return false;
    }

    ID3D11DeviceContext* context = native_context_for(cmd_list);
    if (context == nullptr) {
        if (first_time("hud-context")) {
            edrt_log("EDRT: HUD blur idle — no native D3D11 context (falling back to the Present path)");
        }
        return false;
    }

    // Panel "Velocity resolution": half = half size (default), full = same size as the scene.
    const bool velocity_full = config().velocity_full;
    const uint32_t velocity_w = velocity_full ? scene_w : (scene_w + 1) / 2;
    const uint32_t velocity_h = velocity_full ? scene_h : (scene_h + 1) / 2;
    gpu::OwnedTexture& velocity =
        g_velocity_texture.acquire(device, velocity_w, velocity_h, api::format::r16g16_float);
    // Scene color can't be sampled and written at once: copy it to a same-size same-format copy first, and blur only reads the copy
    gpu::OwnedTexture& copy =
        g_scene_color_copy.acquire(device, scene_w, scene_h, color_desc.texture.format);
    const api::resource_view color_rtv = g_scene_color_view.acquire(device, color);
    const api::resource_view depth_srv =
        g_depth_view.acquire(device, scene.depth, static_cast<void*>(context), nullptr);
    g_depth_view.copy_from(device, scene.depth);  // when using our own depth copy, copy this frame's depth first
    if (!velocity.valid() || !copy.valid() || color_rtv.handle == 0 || depth_srv.handle == 0) {
        if (first_time("hud-resources")) {
            edrt_log("EDRT: HUD blur idle — cannot prepare velocity/copy/RTV "
                     "(falling back to the Present path)");
        }
        return false;
    }

    // What's wanted here is this frame's main camera: before the HUD draw all scene draws have been counted, so
    // promote the candidate. When Present calls it again the candidates are already cleared, so the camera won't
    // be moved a second time.
    camera_frame_end();

    const float blur_taps = blur_taps_now();
    MotionConstants constants = {};
    fill_constants(constants, scene_w, scene_h, blur_taps);

    const api::resource_view views[4] = {depth_srv, velocity.srv, g_depth_view.stencil(), copy.srv};
    const api::sampler samplers[2] = {g_depth_sampler, g_velocity_sampler};

    api::descriptor_table_update view_update = {};
    view_update.binding = 0;
    view_update.count = 4;
    view_update.type = api::descriptor_type::shader_resource_view;
    view_update.descriptors = views;

    api::descriptor_table_update sampler_update = {};
    sampler_update.binding = 0;
    sampler_update.count = 2;
    sampler_update.type = api::descriptor_type::sampler;
    sampler_update.descriptors = samplers;

    const api::viewport velocity_viewport = {0.0f, 0.0f, static_cast<float>(velocity_w),
                                             static_cast<float>(velocity_h), 0.0f, 1.0f};
    const api::viewport scene_viewport = {0.0f, 0.0f, static_cast<float>(scene_w),
                                          static_cast<float>(scene_h), 0.0f, 1.0f};

    // Our two fullscreen draws are not scene draws; don't let frame_tracking count them toward the main camera.
    frame_tracking_pause_draws(true);
    g_in_pass = true;

    // GPU timing: pass 1 start. Pass 2 start goes after CopyResource (the copy is not counted in pass time).
    const bool timing = gpu_timing_begin(context);

    // pass 1: scene depth -> velocity texture (size per VelocityResolution)
    cmd_list->bind_render_targets_and_depth_stencil(1, &velocity.rtv);
    cmd_list->bind_viewports(0, 1, &velocity_viewport);
    cmd_list->bind_pipeline(api::pipeline_stage::all_graphics, g_velocity_pipeline);
    cmd_list->push_constants(api::shader_stage::pixel, g_layout, 0, 0, kConstantValues, &constants);
    cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 1, view_update);
    cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 2, sampler_update);
    cmd_list->draw(3, 1, 0, 0);
    if (timing) {
        gpu_timing_mark(context, 1);
    }

    // pass 2: scene color copy -> scene color RT. Copy first, then draw, so reads and writes never touch the same
    // texture. Goes through the native context (same approach as the depth/backbuffer copies): in ReShade's DX11
    // backend the resource handle is the native ID3D11Resource*, and CopyResource requires both sides to have the
    // same size and format.
    context->CopyResource(reinterpret_cast<ID3D11Resource*>(copy.resource.handle),
                          reinterpret_cast<ID3D11Resource*>(color.handle));
    if (timing) {
        gpu_timing_mark(context, 2);
    }

    cmd_list->bind_render_targets_and_depth_stencil(1, &color_rtv);
    cmd_list->bind_viewports(0, 1, &scene_viewport);
    cmd_list->bind_pipeline(api::pipeline_stage::all_graphics, pipeline);
    // After switching pipelines, constants and descriptors must be pushed again, or sampling always returns 0 (same pitfall as the debug pass)
    cmd_list->push_constants(api::shader_stage::pixel, g_layout, 0, 0, kConstantValues, &constants);
    cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 1, view_update);
    cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 2, sampler_update);
    cmd_list->draw(3, 1, 0, 0);
    if (timing) {
        gpu_timing_mark(context, 3);
        gpu_timing_finish(context);
    }

    g_in_pass = false;
    frame_tracking_pause_draws(false);
    // The camera is already promoted at the injection point; the remaining HUD/post-processing draws this frame
    // no longer count toward the candidate, so Present's camera_frame_end doesn't swap the main camera for the
    // HUD view.
    frame_tracking_stop_draw_counting();
    restore_game_state(cmd_list);
    log_heartbeat();

    g_hud_blur_ran = true;
    if (first_time("hud-pass-running")) {
        edrt_log("EDRT: HUD blur injected before the HUD draw (%ux%u scene, %ux%u velocity, fmt %u)", scene_w,
                 scene_h, velocity_w, velocity_h, static_cast<unsigned>(color_desc.texture.format));
    }
    return true;
}

// ---- Pipeline diagnostics (LogPipelines=1) --------------------------------------------------------
// Investigating "why didn't HUD injection trigger": did the configured hash never appear among registered
// pixel shaders, or did it appear while scene targets weren't bound. Read-only statistics, no rendering changes.
struct PsDrawStat {
    uint64_t draws = 0;        // number of draws this second with this PS bound
    uint64_t scene_draws = 0;  // of which scene targets were bound
    bool hud = false;          // whether it equals a configured HudShaderHash
};
struct PsDiagEntry {
    uint64_t hash;
    uint64_t draws;
    uint64_t scene_draws;
    bool hud;
};
std::unordered_map<uint64_t, PsDrawStat> g_pipeline_window;  // the current second
std::vector<PsDiagEntry> g_pipeline_snapshot;                // top 12 of the previous second (for the panel)
std::chrono::steady_clock::time_point g_diag_window_start{};
bool g_diag_window_started = false;
uint64_t g_draws_seen = 0;            // total draws received since the logic module loaded (including PSes without a registered hash)
uint64_t g_registered_draws = 0;      // of which draws whose current PS has a hash in the table
uint64_t g_window_draws = 0;          // total draws this second
uint64_t g_window_unregistered = 0;   // draws this second whose PS has no registered hash
uint64_t g_target_hash_draws = 0;     // draws matching HudShaderHash since load (regardless of eligibility)
bool g_target_hash_logged = false;
bool g_no_init_pipeline_logged = false;

bool hud_hash_matches(uint64_t hash) {
    const Config& cfg = config();
    for (int i = 0; i < cfg.hud_hash_count; ++i) {
        if (cfg.hud_hashes[i] == hash) {
            return true;
        }
    }
    return false;
}

// Called once per game draw (excluding our own injected ones): accumulates the counters.
void note_pipeline_draw() {
    ++g_draws_seen;
    ++g_window_draws;
    const uint64_t hash = pixel_shader_hash(g_current_ps);
    if (hash == 0) {
        ++g_window_unregistered;
        return;
    }
    ++g_registered_draws;
    const bool scene_bound = scene_target_bound();
    PsDrawStat& stat = g_pipeline_window[hash];
    ++stat.draws;
    if (scene_bound) {
        ++stat.scene_draws;
    }
    stat.hud = hud_hash_matches(hash);
    if (stat.hud) {
        ++g_target_hash_draws;
        // One-time notice: report on match regardless of whether scene targets are bound or it's eligible. Keeps
        // "the hash never appears" separate from "it appears but isn't eligible".
        if (!g_target_hash_logged) {
            g_target_hash_logged = true;
            const Config& cfg = config();
            const bool eligible = cfg.hud_blur && cfg.hud_hash_count > 0 && !g_hud_blur_ran && !g_debug_view &&
                                  g_blur_enabled && blur_taps_now() >= 1.0f && scene_bound;
            edrt_log("EDRT: HudShaderHash matched a draw (hash 0x%016llx scene_target_bound=%d eligible=%d)",
                     static_cast<unsigned long long>(hash), scene_bound ? 1 : 0, eligible ? 1 : 0);
        }
    }
}

// Once per second: sort, save the snapshot, log one aggregate line if needed (LogPipelines=1); also carries the
// one-time "init_pipeline never called back for a pixel shader" notice.
void tick_pipeline_diag() {
    const auto now = std::chrono::steady_clock::now();
    if (!g_diag_window_started) {
        g_diag_window_started = true;
        g_diag_window_start = now;
        return;
    }
    if (now - g_diag_window_start < std::chrono::seconds(1)) {
        return;
    }
    g_diag_window_start = now;

    // Draws were received yet none had a PS in the table (table empty, or only our own pass shaders -- those were
    // registered through the same init_pipeline while build_pipelines ran): either ReShade's DX11 backend doesn't
    // call init_pipeline back for pixel shaders, or the logic module was hot-swapped in and the game's old
    // pipelines are never rebuilt. Report only once. The "since load" qualifier also covers the hot-swap case.
    if (g_draws_seen > 0 && g_registered_draws == 0 && !g_no_init_pipeline_logged) {
        g_no_init_pipeline_logged = true;
        edrt_log("EDRT: init_pipeline never fired for pixel shaders (0 of %llu draws had a registered PS hash "
                 "since the logic module loaded; %zu pipelines registered)",
                 static_cast<unsigned long long>(g_draws_seen), g_pipeline_hashes.size());
    }

    std::vector<PsDiagEntry> entries;
    entries.reserve(g_pipeline_window.size());
    for (const auto& kv : g_pipeline_window) {
        entries.push_back({kv.first, kv.second.draws, kv.second.scene_draws, kv.second.hud});
    }
    std::sort(entries.begin(), entries.end(), [](const PsDiagEntry& a, const PsDiagEntry& b) {
        if (a.draws != b.draws) {
            return a.draws > b.draws;
        }
        return a.hash < b.hash;
    });
    if (!entries.empty()) {
        g_pipeline_snapshot.assign(entries.begin(), entries.begin() + std::min<size_t>(entries.size(), 12));
    }

    if (config().log_pipelines) {
        // Compact single line (edrt_log only has 512 bytes):
        //   p=total registered pipelines  d=draws this second  u=draws this second whose PS has no registered hash
        //   hud=draws matching HudShaderHash since the logic module loaded (cumulative, regardless of scene target binding)
        // Entries: 0x<16 hex digits> x<draws this second> s<of which scene targets bound>, * = equals HudShaderHash;
        // sorted by draw count descending, at most 12.
        std::string line = "EDRT: ps1s p=" + std::to_string(g_pipeline_hashes.size()) +
                           " d=" + std::to_string(g_window_draws) + " u=" + std::to_string(g_window_unregistered) +
                           " hud=" + std::to_string(g_target_hash_draws);
        const size_t shown = std::min<size_t>(entries.size(), 12);
        for (size_t i = 0; i < shown; ++i) {
            char item[64] = {};
            std::snprintf(item, sizeof(item), "0x%016llx x%llu s%llu%s",
                          static_cast<unsigned long long>(entries[i].hash),
                          static_cast<unsigned long long>(entries[i].draws),
                          static_cast<unsigned long long>(entries[i].scene_draws), entries[i].hud ? "*" : "");
            line += " | ";
            line += item;
        }
        if (shown == 0) {
            line += " | (no registered PS draws this second)";
        }
        edrt_log("%s", line.c_str());
    }

    g_pipeline_window.clear();
    g_window_draws = 0;
    g_window_unregistered = 0;
}

// Before each draw: whether the current pixel shader is a configured HUD hash and whether scene targets are bound.
// On match, inject; if injection fails the flag isn't set, and Present runs the old path's blur as usual (fail-open).
void maybe_hud_blur(api::command_list* cmd_list) {
    const Config& cfg = config();
    if (!cfg.hud_blur || cfg.hud_hash_count <= 0) {
        return;
    }
    if (g_hud_blur_ran || g_debug_view || !g_blur_enabled || blur_taps_now() < 1.0f) {
        return;
    }
    // The HUD is drawn in the main HDR pass; a match only means it's the HUD after the scene content when scene targets are bound.
    if (!scene_target_bound()) {
        return;
    }

    const uint64_t hash = pixel_shader_hash(g_current_ps);
    if (hash == 0 || !hud_hash_matches(hash)) {
        return;
    }
    g_hud_hash_seen = true;
    run_hud_blur(cmd_list);
}

// On first enabling HudBlur, print the watched hashes so the user can confirm in the log that the config was read.
void log_hud_arm_once() {
    const Config& cfg = config();
    if (!cfg.hud_blur || cfg.hud_hash_count <= 0 || !first_time("hud-armed")) {
        return;
    }

    std::string text = "EDRT: HUD blur armed, watching pixel shader hash";
    for (int i = 0; i < cfg.hud_hash_count; ++i) {
        char item[32] = {};
        std::snprintf(item, sizeof(item), "%s0x%016llx", i == 0 ? " " : ", ",
                      static_cast<unsigned long long>(cfg.hud_hashes[i]));
        text += item;
    }
    edrt_log("%s", text.c_str());
}

}  // namespace

void passes_on_bind_pipeline(api::command_list* cmd_list, api::pipeline_stage stages, api::pipeline pipeline) {
    // ReShade's bind_pipeline is called back after the native PSSetShader (reshade_events.hpp around line 932:
    // "Called after: ... ID3D11DeviceContext::PSSetShader"), so what's stored here is the pixel shader the next
    // draw actually uses. Our own bindings during injection don't overwrite it.
    if (!g_in_pass && stages == api::pipeline_stage::pixel_shader) {
        g_current_ps = pipeline.handle;
    }
    on_bind_pipeline(cmd_list, stages, pipeline);
}

void passes_on_bind_viewports(api::command_list* cmd_list, uint32_t first, uint32_t count,
                              const api::viewport* viewports) {
    on_bind_viewports(cmd_list, first, count, viewports);
}

void passes_on_bind_targets(api::command_list* cmd_list, uint32_t count, const api::resource_view* rtvs,
                            api::resource_view dsv) {
    on_bind_targets(cmd_list, count, rtvs, dsv);
}

// The draw / draw_indexed events are called back before the native call (reshade_events.hpp: "Called before:
// ... ID3D11DeviceContext::Draw / DrawIndexed"), so the fullscreen draws injected here are guaranteed to be
// ordered before this HUD draw -- exactly where we want them.
bool passes_on_draw(api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                    uint32_t first_vertex, uint32_t first_instance) {
    (void)vertex_count;
    (void)instance_count;
    (void)first_vertex;
    (void)first_instance;
    if (!g_in_pass) {
        note_pipeline_draw();  // diagnostic statistics (read-only)
        maybe_hud_blur(cmd_list);
    }
    return false;  // never intercept this draw
}

bool passes_on_draw_indexed(api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                            uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
    (void)index_count;
    (void)instance_count;
    (void)first_index;
    (void)vertex_offset;
    (void)first_instance;
    if (!g_in_pass) {
        note_pipeline_draw();  // diagnostic statistics (read-only)
        maybe_hud_blur(cmd_list);
    }
    return false;
}

void passes_on_init_pipeline(api::device* device, api::pipeline_layout layout, uint32_t subobject_count,
                             const api::pipeline_subobject* subobjects, api::pipeline pipeline) {
    (void)device;
    (void)layout;
    register_pipeline_hash(subobject_count, subobjects, pipeline);
}

void passes_run(api::command_queue* queue, api::swapchain* swapchain) {
    config_poll();  // re-read when edrt.cfg changes; changing DebugView / VelocityScale / HudBlur needs no restart
    poll_hotkey();  // PGUP toggles blur A/B
    tick_pipeline_diag();  // once-per-second pipeline aggregate log (LogPipelines=1) + one-time notices

    // On first enabling HudBlur print the watched hashes; when nothing ever matches, give a hint (not a silent failure).
    log_hud_arm_once();
    if (config().hud_blur && config().hud_hash_count > 0 && !g_hud_hash_seen) {
        if (++g_hud_hash_miss_frames == 600 && first_time("hud-no-match")) {
            edrt_log("EDRT: HudBlur=1 but no eligible HUD draw in 600 frames "
                     "(needs a HudShaderHash match while the scene target is bound); "
                     "still using the Present path");
        }
    } else {
        g_hud_hash_miss_frames = 0;
    }

    if (queue == nullptr || swapchain == nullptr) {
        return;
    }

    // The HUD injection point only gets a command_list; keep a copy of the native context here as a fallback
    g_last_queue_native = reinterpret_cast<void*>(queue->get_native());
    // Read back the GPU timing from two frames ago here each frame (the Present path and the HUD injection path record the same slots)
    gpu_timing_poll(reinterpret_cast<ID3D11DeviceContext*>(g_last_queue_native));

    // Already injected before the HUD draw this frame: Present doesn't run the pass again, to avoid blurring the HUD as well.
    const bool hud_ran = g_hud_blur_ran;
    g_hud_blur_ran = false;

    api::command_list* cmd_list = queue->get_immediate_command_list();
    if (cmd_list == nullptr) {
        return;
    }
    api::device* device = cmd_list->get_device();
    if (device == nullptr) {
        return;
    }

    const api::resource back_buffer = swapchain->get_back_buffer(0);
    if (back_buffer.handle == 0) {
        return;
    }
    const api::resource_desc back_buffer_desc = device->get_resource_desc(back_buffer);
    const uint32_t back_buffer_w = back_buffer_desc.texture.width;
    const uint32_t back_buffer_h = back_buffer_desc.texture.height;

    // Build the layout and samplers first (pipelines need the layout), then decide whether to compile shaders. Even
    // if this frame was already drawn by HUD injection, this step must still run, or shader hot reload would stall.
    if (!ensure_layout(device) || !ensure_samplers(device)) {
        return;
    }
    watch_shader(device, back_buffer_desc.texture.format);

    if (hud_ran) {
        return;  // HUD injection already wrote the scene color; Present only keeps bookkeeping such as hot reload
    }
    if (!pipelines_ready()) {
        return;
    }

    const SceneTargets& scene = scene_targets();
    const CameraState& cam = camera_state();

    if (!scene.ready || scene.depth == 0) {
        if (first_time("no-scene")) {
            edrt_log("EDRT: velocity pass idle — scene target not identified yet");
        }
        return;
    }
    if (!cam.decode_valid || !cam.current.valid || !cam.previous.valid) {
        if (first_time("no-camera")) {
            edrt_log("EDRT: velocity pass idle — waiting for two valid camera frames");
        }
        return;
    }
    if (!(cam.near_plane > 0.0f) || !(cam.fov_y_rad > 0.0f) || !(cam.aspect > 0.0f)) {
        if (first_time("bad-camera")) {
            edrt_log("EDRT: velocity pass idle — bad camera params (near %.4f, fov %.4f, aspect %.4f)",
                     cam.near_plane, cam.fov_y_rad, cam.aspect);
        }
        return;
    }

    const uint32_t scene_w = static_cast<uint32_t>(scene.width);
    const uint32_t scene_h = static_cast<uint32_t>(scene.height);
    // Panel "Velocity resolution": half = half size (default), full = same size as the scene.
    const bool velocity_full = config().velocity_full;
    const uint32_t velocity_w = velocity_full ? scene_w : (scene_w + 1) / 2;
    const uint32_t velocity_h = velocity_full ? scene_h : (scene_h + 1) / 2;

    gpu::OwnedTexture& velocity = g_velocity_texture.acquire(device, velocity_w, velocity_h,
                                                            api::format::r16g16_float);
    // Scene color can't be sampled and written at once: the blur pass samples a full copy of the backbuffer
    // (same size, same format). The texture is cached by (size, format) and reused across frames; built once here,
    // then each frame is only one CopyResource.
    gpu::OwnedTexture& backbuffer_copy = g_backbuffer_copy.acquire(
        device, back_buffer_w, back_buffer_h, back_buffer_desc.texture.format);
    const api::resource_view depth_srv = g_depth_view.acquire(
        device, scene.depth, reinterpret_cast<void*>(queue->get_native()),
        reinterpret_cast<void*>(swapchain->get_native()));
    // When using our own depth copy, copy this frame's game depth block over first
    g_depth_view.copy_from(device, scene.depth);
    const api::resource_view back_buffer_rtv = g_backbuffer_view.acquire(device, back_buffer);
    if (!velocity.valid() || depth_srv.handle == 0 || back_buffer_rtv.handle == 0) {
        return;  // each has already logged one line
    }

    const float blur_taps = blur_taps_now();
    auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(queue->get_native());
    const bool blur_active =
        !g_debug_view && blur_taps >= 1.0f && backbuffer_copy.valid() && native_context != nullptr;
    // t3 is only read by ps_blur; when the copy can't be built, use the depth view as a placeholder to keep all
    // four descriptor slots valid. The first two passes don't read t3, so the placeholder doesn't affect them.
    const api::resource_view scene_srv = backbuffer_copy.valid() ? backbuffer_copy.srv : depth_srv;

    MotionConstants constants = {};
    fill_constants(constants, scene_w, scene_h, blur_taps);

    if (first_time("pass2-branch")) {
        edrt_log("EDRT: pass 2 branch debug=%d blur_active=%d taps=%.0f copy=%d ctx=%p", g_debug_view ? 1 : 0,
                 blur_active ? 1 : 0, blur_taps, backbuffer_copy.valid() ? 1 : 0,
                 static_cast<void*>(native_context));
    }
    const api::resource_view views[4] = {depth_srv, velocity.srv, g_depth_view.stencil(), scene_srv};
    const api::sampler samplers[2] = {g_depth_sampler, g_velocity_sampler};

    api::descriptor_table_update view_update = {};
    view_update.binding = 0;
    view_update.count = 4;
    view_update.type = api::descriptor_type::shader_resource_view;
    view_update.descriptors = views;

    api::descriptor_table_update sampler_update = {};
    sampler_update.binding = 0;
    sampler_update.count = 2;
    sampler_update.type = api::descriptor_type::sampler;
    sampler_update.descriptors = samplers;

    const api::viewport velocity_viewport = {0.0f, 0.0f, static_cast<float>(velocity_w),
                                             static_cast<float>(velocity_h), 0.0f, 1.0f};
    const api::viewport back_buffer_viewport = {0.0f, 0.0f, static_cast<float>(back_buffer_w),
                                                static_cast<float>(back_buffer_h), 0.0f, 1.0f};

    g_in_pass = true;

    // GPU timing: pass 1 start. Pass 2 start is marked before the draw in each of the two branches.
    const bool timing = gpu_timing_begin(native_context);
    bool pass2_timed = false;

    // pass 1: depth -> velocity texture (size per VelocityResolution)
    cmd_list->bind_render_targets_and_depth_stencil(1, &velocity.rtv);
    cmd_list->bind_viewports(0, 1, &velocity_viewport);
    cmd_list->bind_pipeline(api::pipeline_stage::all_graphics, g_velocity_pipeline);
    cmd_list->push_constants(api::shader_stage::pixel, g_layout, 0, 0, kConstantValues, &constants);
    cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 1, view_update);
    cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 2, sampler_update);
    cmd_list->draw(3, 1, 0, 0);
    if (timing) {
        gpu_timing_mark(native_context, 1);
    }

    // pass 2: debug view writes back to the backbuffer; otherwise the backbuffer copy is run through floral box filter along velocity
    if (g_debug_view) {
        cmd_list->bind_render_targets_and_depth_stencil(1, &back_buffer_rtv);
        cmd_list->bind_viewports(0, 1, &back_buffer_viewport);
        cmd_list->bind_pipeline(api::pipeline_stage::all_graphics, g_debug_pipeline);
        // After switching pipelines, bindings must be pushed again: descriptors pushed in pass 1 are invalidated
        // by bind_pipeline (observed as the debug pass sampling both textures always returning 0 while the cbuffer
        // still worked).
        cmd_list->push_constants(api::shader_stage::pixel, g_layout, 0, 0, kConstantValues, &constants);
        cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 1, view_update);
        cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 2, sampler_update);
        if (timing) {
            gpu_timing_mark(native_context, 2);
        }
        cmd_list->draw(3, 1, 0, 0);
        pass2_timed = true;
    } else if (blur_active) {
        // First copy this frame's whole backbuffer into the copy; after that only the copy is read and only the
        // backbuffer written. Goes through the native context (same approach as the depth copy): in ReShade's DX11
        // backend the resource handle is the native ID3D11Resource*, and CopyResource requires both sides to have
        // the same size and format.
        native_context->CopyResource(reinterpret_cast<ID3D11Resource*>(backbuffer_copy.resource.handle),
                                     reinterpret_cast<ID3D11Resource*>(back_buffer.handle));
        if (timing) {
            gpu_timing_mark(native_context, 2);
        }

        cmd_list->bind_render_targets_and_depth_stencil(1, &back_buffer_rtv);
        cmd_list->bind_viewports(0, 1, &back_buffer_viewport);
        cmd_list->bind_pipeline(api::pipeline_stage::all_graphics, g_blur_pipeline);
        // Same as the debug pass: after switching pipelines, constants and descriptors must be pushed again, or sampling always returns 0
        cmd_list->push_constants(api::shader_stage::pixel, g_layout, 0, 0, kConstantValues, &constants);
        cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 1, view_update);
        cmd_list->push_descriptors(api::shader_stage::pixel, g_layout, 2, sampler_update);
        cmd_list->draw(3, 1, 0, 0);
        pass2_timed = true;
    }
    if (timing) {
        if (!pass2_timed) {
            gpu_timing_mark(native_context, 2);  // no pass 2: its time counts as 0
        }
        gpu_timing_mark(native_context, 3);
        gpu_timing_finish(native_context);
    }

    g_in_pass = false;
    restore_game_state(cmd_list);
    log_heartbeat();

    if (first_time("pass-running")) {
        edrt_log("EDRT: velocity pass running (%ux%u scene, %ux%u velocity)", scene_w, scene_h, velocity_w,
                 velocity_h);
    }
}

// ReShade overlay callback: the panel is drawn in the logic module (hot-swappable). Control values are changed
// directly in memory (effective this/next frame), then config_save() writes them back to edrt.cfg; config_save
// refreshes the file stamp, so config_poll won't overwrite the panel with old values.
void passes_overlay(api::effect_runtime* runtime) {
    (void)runtime;
    if (imgui_function_table_instance() == nullptr) {
        return;  // the host didn't pass in the ImGui function table (ReShade without ImGui already fails at register_addon)
    }

    ImGui::Begin("EDRT", nullptr, 0);

    // Same state as PGUP: PGUP and the panel checkbox see each other. Like PGUP it's a runtime toggle, not written to cfg.
    bool enabled = g_blur_enabled;
    if (ImGui::Checkbox("Enabled", &enabled)) {
        g_blur_enabled = enabled;
        edrt_log("EDRT: blur %s (panel)", enabled ? "on" : "off");
    }

    // Strength 0-2, written back to BlurStrength; the next fill_constants reads the new value.
    float strength = config().blur_strength;
    if (ImGui::SliderFloat("Strength", &strength, 0.0f, 1.0f, "%.2f", 0)) {
        mutable_config().blur_strength = strength;
        config_save();
    }

    // Debug view: shares g_debug_view with poll_hotkey. After the change, sync g_cfg_debug_last to the new value,
    // otherwise poll_hotkey would treat this change as "cfg was changed externally" and log again.
    bool debug = g_debug_view;
    if (ImGui::Checkbox("Debug view", &debug)) {
        g_debug_view = debug;
        g_cfg_debug_last = debug;
        mutable_config().debug_view = debug;
        config_save();
    }

    // Velocity resolution: half / full -> VelocityResolution; next frame acquire rebuilds the velocity texture at the new size.
    int resolution = config().velocity_full ? 1 : 0;
    if (ImGui::RadioButton("1/2", &resolution, 0)) {
        if (config().velocity_full) {
            mutable_config().velocity_full = false;
            config_save();
        }
    }
    ImGui::SameLine(0.0f, 0.0f);
    if (ImGui::RadioButton("1/1", &resolution, 1)) {
        if (!config().velocity_full) {
            mutable_config().velocity_full = true;
            config_save();
        }
    }

    // Read-only: average of (pass 1 + pass 2) over the last 30 valid samples; no samples yet or queries can't be
    // created -> n/a.
    float ms = 0.0f;
    if (gpu_timing_average(ms)) {
        ImGui::Text("Effect time (ms): %.3f", ms);
    } else {
        ImGui::TextUnformatted("Effect time (ms): n/a", nullptr);
    }

    // Diagnostics: pixel shaders seen in the last second (descending by draw count, at most 12), handy for
    // screenshots; the same data as the LogPipelines=1 per-second log.
    ImGui::Separator();
    ImGui::Text("Registered pipelines: %llu  draws this second: %llu  unregistered PS: %llu  HUD hash hits (total): %llu",
                static_cast<unsigned long long>(g_pipeline_hashes.size()),
                static_cast<unsigned long long>(g_window_draws),
                static_cast<unsigned long long>(g_window_unregistered),
                static_cast<unsigned long long>(g_target_hash_draws));
    if (g_pipeline_snapshot.empty()) {
        ImGui::TextUnformatted("Recent PS hashes: (none yet)", nullptr);
    } else {
        ImGui::TextUnformatted("PS hashes in the last second (by draw count):", nullptr);
        for (const PsDiagEntry& entry : g_pipeline_snapshot) {
            ImGui::Text("0x%016llx  x%llu  scene=%llu%s", static_cast<unsigned long long>(entry.hash),
                        static_cast<unsigned long long>(entry.draws),
                        static_cast<unsigned long long>(entry.scene_draws), entry.hud ? "  *HUD" : "");
        }
    }

    if (ImGui::Button("Recompile HLSL", ImVec2(0.0f, 0.0f))) {
        g_force_recompile = true;  // the next Present's watch_shader ignores the stamp and recompiles
        edrt_log("EDRT: HLSL recompile requested (panel)");
    }

    ImGui::End();
}

void passes_shutdown(api::device* device) {
    if (device == nullptr) {
        return;
    }

    release_gpu_timing();
    g_velocity_texture.destroy(device);
    g_backbuffer_copy.destroy(device);
    g_scene_color_copy.destroy(device);
    g_depth_view.destroy(device);
    g_backbuffer_view.destroy(device);
    g_scene_color_view.destroy(device);

    if (g_depth_sampler.handle != 0) {
        device->destroy_sampler(g_depth_sampler);
        g_depth_sampler = {0};
    }
    if (g_velocity_sampler.handle != 0) {
        device->destroy_sampler(g_velocity_sampler);
        g_velocity_sampler = {0};
    }
    if (g_velocity_pipeline.handle != 0) {
        device->destroy_pipeline(g_velocity_pipeline);
        g_velocity_pipeline = {0};
    }
    if (g_debug_pipeline.handle != 0) {
        device->destroy_pipeline(g_debug_pipeline);
        g_debug_pipeline = {0};
    }
    if (g_blur_pipeline.handle != 0) {
        device->destroy_pipeline(g_blur_pipeline);
        g_blur_pipeline = {0};
    }
    if (g_scene_blur_pipeline.handle != 0) {
        device->destroy_pipeline(g_scene_blur_pipeline);
        g_scene_blur_pipeline = {0};
    }
    g_scene_blur_format = api::format::unknown;
    if (g_vs_blob != nullptr) {
        g_vs_blob->Release();
        g_vs_blob = nullptr;
    }
    if (g_ps_blur_blob != nullptr) {
        g_ps_blur_blob->Release();
        g_ps_blur_blob = nullptr;
    }
    if (g_layout.handle != 0) {
        device->destroy_pipeline_layout(g_layout);
        g_layout = {0};
    }

    g_stamp_size = 0;
    g_stamp_mtime = 0;
    g_build_attempted = false;
    g_last_error.clear();
}

}  // namespace edrt
