// EDRT host: loaded once by ReShade at process startup, never changed afterward.
// It does only three things: registers itself and all events with ReShade, forwards events unchanged
// to the current logic module, and in present checks whether edrt_logic.dll has been replaced.
//
// Why event registration must stay here: ReShade's registration API is an exported function, and
// changing the callback table while present is dispatching risks a crash; also, the logic module is
// not an add-on registered by ReShade, so calling the registration functions from it (its module-local
// get_current_module_handle() is nullptr) cannot reach the correct callback table.
//
// Why hot-swap does not unload the old module: the host only swaps a function-table pointer, but the
// old module's code addresses may still be referenced by some stack frame, and FreeLibrary would leave
// dangling pointers. Each hot-swap copies the new file to edrt_logic_<n>.dll and loads it; the old
// module stays in memory -- a deliberate leak of a few MB per swap.
// ImGui declarations must come in before reshade.hpp: reshade_overlay.hpp only expands when
// IMGUI_VERSION_NUM is defined, and only then does reshade::register_addon also fetch the function
// table (see the #if in reshade.hpp).
#define ImTextureID ImU64
#include <imgui.h>
#include <edrt/imgui_compat.hpp>

#include <edrt/log.hpp>
#include <edrt/logic_api.hpp>

#include <filesystem>
#include <string>

#include <reshade.hpp>

#include "paths.hpp"

namespace {

const edrt::LogicApi* g_logic = nullptr;
int g_generation = 0;
bool g_have_stamp = false;
uint64_t g_stamp_size = 0;
uint64_t g_stamp_mtime = 0;
// Asking for file attributes every frame is pure waste (at 100 fps that's 200 syscalls per second);
// check every 30 frames, a 0.3 second delay is imperceptible to a human.
int g_frames_until_poll = 0;

const std::string& base_path() {
    static const std::string path = edrt::addon_base_path();
    return path;
}

// Logs from the logic module ultimately have to come through here: only the host registered with
// ReShade, so only then does ReShadeLogMessage recognize our module handle.
void host_log(const char* text) { reshade::log::message(reshade::log::level::info, text); }

// The services table handed to the logic module. The base path is fetched only the first time (by then
// ReShade has finished loading), and the string must live until process exit, so it goes in a
// function-local static.
const edrt::HostServices& host_services() {
    static const std::string base = edrt::addon_base_path();
    // After the host itself calls register_addon, imgui_function_table_instance() holds the table exported
    // by ReShade; the logic module's own copy is empty, so it can only get it from here.
    static const edrt::HostServices services = {&host_log, base.c_str(),
                                                reinterpret_cast<const void*>(imgui_function_table_instance())};
    return services;
}

bool read_logic_stamp(uint64_t& size, uint64_t& mtime) {
    std::error_code ec;
    const std::string path = base_path() + edrt::kLogicFileName;
    const auto bytes = std::filesystem::file_size(path, ec);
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

// Load a new logic module and switch over. On failure nothing changes and the old module keeps running.
bool load_logic() {
    const std::string base = base_path();
    const std::string source = base + edrt::kLogicFileName;
    const std::string copy = base + "edrt_logic_" + std::to_string(++g_generation) + ".dll";

    std::error_code ec;
    std::filesystem::copy_file(source, copy, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        edrt::edrt_log("EDRT: cannot copy logic module (%s)", ec.message().c_str());
        return false;
    }

    HMODULE module = LoadLibraryA(copy.c_str());
    if (module == nullptr) {
        edrt::edrt_log("EDRT: LoadLibrary failed: %s", copy.c_str());
        return false;
    }

    const auto entry = reinterpret_cast<edrt::LogicEntryFn>(
        reinterpret_cast<void*>(GetProcAddress(module, edrt::kLogicEntryName)));
    if (entry == nullptr) {
        edrt::edrt_log("EDRT: entry %s missing in %s", edrt::kLogicEntryName, copy.c_str());
        return false;
    }

    const edrt::LogicApi* api = entry();
    // Compare versions before touching other fields: an old logic module's function table is shorter than the
    // new version's, so reading new fields first would go out of bounds.
    if (api == nullptr || api->version != edrt::kLogicApiVersion) {
        edrt::edrt_log("EDRT: logic ABI mismatch (got v%u, want v%u)", api != nullptr ? api->version : 0u,
                       edrt::kLogicApiVersion);
        return false;
    }
    // Matching version is not enough: the forwarding functions no longer null-check each slot, so the function
    // table must be complete.
    const bool complete = api->init != nullptr && api->shutdown != nullptr &&
                          api->present != nullptr && api->init_device != nullptr &&
                          api->destroy_device != nullptr && api->init_swapchain != nullptr &&
                          api->create_resource != nullptr && api->bind_targets != nullptr &&
                          api->draw != nullptr && api->draw_indexed != nullptr &&
                          api->bind_pipeline != nullptr && api->bind_viewports != nullptr &&
                          api->map_buffer != nullptr && api->unmap_buffer != nullptr &&
                          api->update_buffer != nullptr && api->init_pipeline != nullptr && api->overlay != nullptr;
    if (!complete) {
        edrt::edrt_log("EDRT: logic ABI incomplete (v%u)", api->version);
        return false;
    }

    // First let the old module step down (release its GPU resources), then let the new module take over: the two
    // must not hold the same pipelines at once.
    if (g_logic != nullptr) {
        g_logic->shutdown();
    }
    g_logic = api;
    g_logic->init(&host_services());
    edrt::edrt_log("EDRT: logic module active (%s)", copy.c_str());
    return true;
}

void maybe_reload_logic() {
    if (g_frames_until_poll > 0) {
        --g_frames_until_poll;
        return;
    }
    g_frames_until_poll = 30;
    uint64_t size = 0;
    uint64_t mtime = 0;
    if (!read_logic_stamp(size, mtime)) {
        return;
    }
    if (g_have_stamp && size == g_stamp_size && mtime == g_stamp_mtime) {
        return;
    }
    // Record the timestamp first: even if loading fails, retry only when the file changes again, not every frame
    g_have_stamp = true;
    g_stamp_size = size;
    g_stamp_mtime = mtime;
    load_logic();
}

// Each forwarding function below must have a parameter list matching the addon_event traits verbatim,
// or the register_event step won't compile.
void on_present(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect, uint32_t dirty_rect_count,
                const reshade::api::rect* dirty_rects) {
    maybe_reload_logic();
    if (g_logic != nullptr) {
        g_logic->present(queue, swapchain, source_rect, dest_rect, dirty_rect_count, dirty_rects);
    }
}

void on_init_device(reshade::api::device* device) {
    if (g_logic != nullptr) {
        g_logic->init_device(device);
    }
}

void on_destroy_device(reshade::api::device* device) {
    if (g_logic != nullptr) {
        g_logic->destroy_device(device);
    }
}

void on_init_swapchain(reshade::api::swapchain* swapchain, bool resize) {
    if (g_logic != nullptr) {
        g_logic->init_swapchain(swapchain, resize);
    }
}

bool on_create_resource(reshade::api::device* device, reshade::api::resource_desc& desc,
                        reshade::api::subresource_data* initial_data, reshade::api::resource_usage initial_state) {
    return g_logic != nullptr && g_logic->create_resource(device, desc, initial_data, initial_state);
}

void on_bind_targets(reshade::api::command_list* cmd_list, uint32_t count, const reshade::api::resource_view* rtvs,
                     reshade::api::resource_view dsv) {
    if (g_logic != nullptr) {
        g_logic->bind_targets(cmd_list, count, rtvs, dsv);
    }
}

bool on_draw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
             uint32_t first_vertex, uint32_t first_instance) {
    return g_logic != nullptr && g_logic->draw(cmd_list, vertex_count, instance_count, first_vertex, first_instance);
}

bool on_draw_indexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                     uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
    return g_logic != nullptr &&
           g_logic->draw_indexed(cmd_list, index_count, instance_count, first_index, vertex_offset, first_instance);
}

void on_bind_pipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                      reshade::api::pipeline pipeline) {
    if (g_logic != nullptr) {
        g_logic->bind_pipeline(cmd_list, stages, pipeline);
    }
}

void on_bind_viewports(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                       const reshade::api::viewport* viewports) {
    if (g_logic != nullptr) {
        g_logic->bind_viewports(cmd_list, first, count, viewports);
    }
}

void on_map_buffer(reshade::api::device* device, reshade::api::resource resource, uint64_t offset, uint64_t size,
                   reshade::api::map_access access, void** data) {
    if (g_logic != nullptr) {
        g_logic->map_buffer(device, resource, offset, size, access, data);
    }
}

void on_unmap_buffer(reshade::api::device* device, reshade::api::resource resource) {
    if (g_logic != nullptr) {
        g_logic->unmap_buffer(device, resource);
    }
}

bool on_update_buffer(reshade::api::device* device, const void* data, reshade::api::resource dest, uint64_t dest_offset,
                      uint64_t size) {
    return g_logic != nullptr && g_logic->update_buffer(device, data, dest, dest_offset, size);
}

void on_init_pipeline(reshade::api::device* device, reshade::api::pipeline_layout layout,
                      uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects,
                      reshade::api::pipeline pipeline) {
    if (g_logic != nullptr) {
        g_logic->init_pipeline(device, layout, subobject_count, subobjects, pipeline);
    }
}

// ReShade calls back here while the overlay is visible (registered in the host module; the logic module
// cannot register it itself). Panel drawing and state live in the logic module; the host only forwards.
void on_overlay(reshade::api::effect_runtime* runtime) {
    if (g_logic != nullptr) {
        g_logic->overlay(runtime);
    }
}

}  // namespace

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            if (!reshade::register_addon(module)) {
                return FALSE;  // not a ReShade process, or API version mismatch
            }
            edrt::edrt_log("EDRT: host loaded, api v%u (hot-reload host)", RESHADE_API_VERSION);

            // All events are registered once here and never touched again: the logic module can only receive forwards.
            reshade::register_event<reshade::addon_event::present>(on_present);
            reshade::register_event<reshade::addon_event::init_device>(on_init_device);
            reshade::register_event<reshade::addon_event::destroy_device>(on_destroy_device);
            reshade::register_event<reshade::addon_event::init_swapchain>(on_init_swapchain);
            reshade::register_event<reshade::addon_event::create_resource>(on_create_resource);
            reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(on_bind_targets);
            reshade::register_event<reshade::addon_event::draw>(on_draw);
            reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
            reshade::register_event<reshade::addon_event::bind_pipeline>(on_bind_pipeline);
            reshade::register_event<reshade::addon_event::bind_viewports>(on_bind_viewports);
            reshade::register_event<reshade::addon_event::map_buffer_region>(on_map_buffer);
            reshade::register_event<reshade::addon_event::unmap_buffer_region>(on_unmap_buffer);
            reshade::register_event<reshade::addon_event::update_buffer_region>(on_update_buffer);
            reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
            reshade::register_overlay("EDRT", on_overlay);

            // Try loading once right now: we're not inside event dispatch here, so LoadLibrary runs the new
            // module's CRT initialization; doing it at this moment is safer than waiting for the first present.
            // It's fine if the file is absent; the first present will retry (g_have_stamp is not set yet).
            maybe_reload_logic();
            break;

        case DLL_PROCESS_DETACH:
            if (g_logic != nullptr) {
                g_logic->shutdown();
                g_logic = nullptr;
            }
            reshade::unregister_overlay("EDRT", on_overlay);
            reshade::unregister_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
            reshade::unregister_event<reshade::addon_event::update_buffer_region>(on_update_buffer);
            reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(on_unmap_buffer);
            reshade::unregister_event<reshade::addon_event::map_buffer_region>(on_map_buffer);
            reshade::unregister_event<reshade::addon_event::bind_viewports>(on_bind_viewports);
            reshade::unregister_event<reshade::addon_event::bind_pipeline>(on_bind_pipeline);
            reshade::unregister_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
            reshade::unregister_event<reshade::addon_event::draw>(on_draw);
            reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(on_bind_targets);
            reshade::unregister_event<reshade::addon_event::create_resource>(on_create_resource);
            reshade::unregister_event<reshade::addon_event::init_swapchain>(on_init_swapchain);
            reshade::unregister_event<reshade::addon_event::destroy_device>(on_destroy_device);
            reshade::unregister_event<reshade::addon_event::init_device>(on_init_device);
            reshade::unregister_event<reshade::addon_event::present>(on_present);
            reshade::unregister_addon(module);
            break;

        default:
            break;
    }

    return TRUE;
}
