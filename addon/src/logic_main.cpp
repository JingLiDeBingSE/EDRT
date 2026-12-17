// Logic module entry: the hot-swappable half of the effect; all business code lives here.
//
// It is a plain DLL, not a ReShade add-on: no DllMain, registers nothing with ReShade, and does not
// call any free function in the reshade:: namespace (those internally use the module-local
// get_current_module_handle() to find the add-on, and an unregistered module gets nullptr). All it can
// use is the HostServices passed in by the host and the events forwarded through LogicApi; everything
// else goes through the vtables of api::device / api::command_list objects.
// ImGui declarations must come in before reshade.hpp for reshade_overlay.hpp to expand
// (imgui_function_table_instance and the ImGui:: wrappers are in it). The logic module is not an
// add-on, so the table is passed in by the host through HostServices.
#define ImTextureID ImU64
#include <imgui.h>
#include <edrt/imgui_compat.hpp>

#include <edrt/log.hpp>
#include <edrt/logic_api.hpp>

#include "camera_track.hpp"
#include "frame_tracking.hpp"
#include "logic_services.hpp"
#include "passes.hpp"

namespace {

namespace api = reshade::api;

// Remembered from init_device or the first present; needed in shutdown to release GPU resources.
api::device* g_device = nullptr;
bool g_adopted = false;

void logic_init(const edrt::HostServices* host) {
    edrt::detail::g_host_services = host;
    // The logic module's imgui_function_table_instance() is a module-local static pointer; ImGui::* can
    // only be called after installing the table from the host. If it can't be installed, the host is not
    // a ReShade built with ImGui.
    imgui_function_table_instance() = host != nullptr ? static_cast<const imgui_function_table*>(host->imgui_table)
                                                      : nullptr;
    g_device = nullptr;
    g_adopted = false;
    edrt::edrt_log("EDRT: logic module init");
}

// On hot-swap the host stops the old module first and lets the new one take over. Only GPU resources are
// released here; event unregistration is the host's job.
void logic_shutdown() {
    if (g_device != nullptr) {
        edrt::passes_shutdown(g_device);
        g_device = nullptr;
    }
}

void logic_init_device(api::device* device) {
    g_device = device;
    edrt::edrt_log("EDRT: device created (add-on active, api v%u)", RESHADE_API_VERSION);
}

void logic_destroy_device(api::device* device) {
    edrt::passes_shutdown(device);
    if (g_device == device) {
        g_device = nullptr;  // without a device we can no longer use it to destroy anything
    }
}

void logic_init_swapchain(api::swapchain* swapchain, bool resize) {
    (void)resize;
    edrt::frame_tracking_note_swapchain(swapchain);
}

// Both modules listen to this event: frame_tracking recognizes scene targets, passes records the game's own
// bindings. With one shared function table, dispatch can only happen here, keeping the original registration
// order (frame_tracking first, then passes).
void logic_bind_targets(api::command_list* cmd_list, uint32_t count, const api::resource_view* rtvs,
                        api::resource_view dsv) {
    edrt::frame_tracking_on_bind_targets(cmd_list, count, rtvs, dsv);
    edrt::passes_on_bind_targets(cmd_list, count, rtvs, dsv);
}

// Both modules need to see every draw: frame_tracking counts draws for the main camera, passes decides
// whether the current pixel shader is the HUD and whether to inject before this draw. Return value
// false = do not alter this draw.
bool logic_draw(api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                uint32_t first_vertex, uint32_t first_instance) {
    edrt::frame_tracking_on_draw(cmd_list, vertex_count, instance_count, first_vertex, first_instance);
    return edrt::passes_on_draw(cmd_list, vertex_count, instance_count, first_vertex, first_instance);
}

bool logic_draw_indexed(api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                        uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
    edrt::frame_tracking_on_draw_indexed(cmd_list, index_count, instance_count, first_index, vertex_offset,
                                         first_instance);
    return edrt::passes_on_draw_indexed(cmd_list, index_count, instance_count, first_index, vertex_offset,
                                        first_instance);
}

// Pre-pipeline-creation callback: passes takes the bytecode from the pixel_shader subobject, computes its hash,
// and registers pipeline -> hash.
void logic_init_pipeline(api::device* device, api::pipeline_layout layout, uint32_t subobject_count,
                         const api::pipeline_subobject* subobjects, api::pipeline pipeline) {
    edrt::passes_on_init_pipeline(device, layout, subobject_count, subobjects, pipeline);
}

// ReShade overlay callback (forwarded by the host after registering "EDRT"): panel and timing display both live in passes.
void logic_overlay(api::effect_runtime* runtime) { edrt::passes_overlay(runtime); }

void logic_present(api::command_queue* queue, api::swapchain* swapchain, const api::rect*, const api::rect*,
                   uint32_t, const api::rect*) {
    // The first present after a hot swap catches up on events missed during startup: the swapchain won't
    // emit init_swapchain again, and the device was only handed over once, in init_device.
    if (!g_adopted) {
        g_adopted = true;
        if (queue != nullptr) {
            g_device = queue->get_device();
        }
        edrt::frame_tracking_note_swapchain(swapchain);
    }

    // First pick this frame's main camera, then run the pass (needs both the current/previous matrices),
    // and finally move current along.
    edrt::camera_frame_end();
    edrt::passes_run(queue, swapchain);
    edrt::frame_tracking_frame_end();
}

const edrt::LogicApi kApi = {
    edrt::kLogicApiVersion,
    &logic_init,
    &logic_shutdown,
    &logic_present,
    &logic_init_device,
    &logic_destroy_device,
    &logic_init_swapchain,
    &edrt::frame_tracking_on_create_resource,
    &logic_bind_targets,
    &logic_draw,
    &logic_draw_indexed,
    &edrt::passes_on_bind_pipeline,
    &edrt::passes_on_bind_viewports,
    &edrt::camera_track_on_map_buffer,
    &edrt::camera_track_on_unmap_buffer,
    &edrt::camera_track_on_update_buffer,
    &logic_init_pipeline,
    &logic_overlay,
};

}  // namespace

extern "C" __declspec(dllexport) const edrt::LogicApi* edrt_logic_v1() { return &kApi; }
