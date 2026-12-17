#pragma once

#include <cstdint>

#include <reshade.hpp>

// The only ABI between the host (edrt.addon64) and the logic module (edrt_logic.dll).
// Both sides compile against this same header; fields may only be appended with a version bump;
// the order or types of existing fields must not change.
namespace edrt {

// Services provided by the host for the logic module.
//
// The logic module cannot call any free function in the reshade:: namespace: internally those use the
// module-local get_current_module_handle() to find the add-on, but only the host registered with ReShade,
// so the logic module gets nullptr (ReShadeLogMessage(nullptr, ...) silently drops logs, and registration
// calls cannot reach the correct callback table). Logging and the base path are therefore provided through
// this table filled in by the host.
struct HostServices {
    void (*log)(const char* text);
    const char* base_path;  // trailing separator included, so filenames can be appended directly
    // v3: the ImGui function table exported by ReShade (imgui_function_table_19250). The logic module is
    // not a registered add-on, so its own imgui_function_table_instance() is always null; the host gets
    // the table after register_addon and passes it here, and the logic module installs it into its own
    // instance pointer in init.
    const void* imgui_table;
};

struct LogicApi {
    uint32_t version;
    void (*init)(const HostServices* host);
    void (*shutdown)();  // releases GPU resources; event unregistration is the host's job and untouched here

    // Each slot below corresponds to a ReShade event the host registers in DllMain; signatures match the
    // addon_event traits verbatim (the host-side forwarding functions must be accepted by register_event;
    // mismatched types do not compile).
    void (*present)(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                    const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect,
                    uint32_t dirty_rect_count, const reshade::api::rect* dirty_rects);
    void (*init_device)(reshade::api::device* device);
    void (*destroy_device)(reshade::api::device* device);
    void (*init_swapchain)(reshade::api::swapchain* swapchain, bool resize);
    bool (*create_resource)(reshade::api::device* device, reshade::api::resource_desc& desc,
                            reshade::api::subresource_data* initial_data, reshade::api::resource_usage initial_state);
    void (*bind_targets)(reshade::api::command_list* cmd_list, uint32_t count,
                         const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv);
    bool (*draw)(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                 uint32_t first_vertex, uint32_t first_instance);
    bool (*draw_indexed)(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                         uint32_t first_index, int32_t vertex_offset, uint32_t first_instance);
    void (*bind_pipeline)(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                          reshade::api::pipeline pipeline);
    void (*bind_viewports)(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                           const reshade::api::viewport* viewports);
    void (*map_buffer)(reshade::api::device* device, reshade::api::resource resource, uint64_t offset,
                       uint64_t size, reshade::api::map_access access, void** data);
    void (*unmap_buffer)(reshade::api::device* device, reshade::api::resource resource);
    bool (*update_buffer)(reshade::api::device* device, const void* data, reshade::api::resource dest,
                          uint64_t dest_offset, uint64_t size);

    // v2: forwarded by the host when a pipeline is created (addon_event::init_pipeline, called before the
    // native pipeline is built). The logic side finds the pixel_shader subobject in subobjects, computes
    // its 3Dmigoto hash from the bytecode, and registers pipeline -> hash; draw-time lookups in this table
    // identify the HUD's pixel shader.
    void (*init_pipeline)(reshade::api::device* device, reshade::api::pipeline_layout layout,
                          uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects,
                          reshade::api::pipeline pipeline);

    // v3: ReShade's overlay callback (forwarded after the host calls register_overlay("EDRT", ...)).
    // The panel is drawn in the logic module; changing parameters, writing cfg, and reading timings all
    // happen there; the host only forwards.
    void (*overlay)(reshade::api::effect_runtime* runtime);
};

constexpr uint32_t kLogicApiVersion = 3;

using LogicEntryFn = const LogicApi* (*)();
constexpr const char* kLogicEntryName = "edrt_logic_v1";

// The host watches this file; when its size or mtime changes, a new copy is hot-swapped in.
constexpr const char* kLogicFileName = "edrt_logic.dll";

}  // namespace edrt
