#pragma once

#include <cstdint>

#include <reshade.hpp>

namespace edrt::gpu {

// A texture we create ourselves that can be used as both SRV and RTV (the velocity texture is one).
struct OwnedTexture {
    reshade::api::resource resource = {0};
    reshade::api::resource_view srv = {0};
    reshade::api::resource_view rtv = {0};
    uint32_t width = 0;
    uint32_t height = 0;
    reshade::api::format format = reshade::api::format::unknown;

    bool valid() const { return resource.handle != 0 && srv.handle != 0 && rtv.handle != 0; }
};

// Cache one intermediate target by (width, height, format) and reuse it across frames; destroy and recreate
// only when size or format changes. This effect needs only one or two, so there is no general-purpose pool.
class TextureCache {
public:
    OwnedTexture& acquire(reshade::api::device* device, uint32_t width, uint32_t height,
                          reshade::api::format format);
    void destroy(reshade::api::device* device);

private:
    OwnedTexture slot_;
};

// SRV of the scene depth: cached by resource handle, recreated only when the handle changes.
// First create the view directly on the game's depth; when ReShade's DX11 backend refuses (with typeless + SRV
// binding all in place it still failed in testing), fall back to "copy the typeless depth texture ourselves"
// and sample our own copy.
class DepthViewCache {
public:
    // queue_native: native handle of the command queue (ID3D11DeviceContext*). ReShade's device->get_native()
    // does not necessarily hand out an ID3D11Device* on the DX11 backend, so there is a fallback that calls
    // GetDevice() on the context.
    reshade::api::resource_view acquire(reshade::api::device* device, uint64_t depth_handle,
                                        void* queue_native, void* swapchain_native);

    // Called every frame: copy the game depth block into our own native texture (same 64-bit typeless format,
    // so the copy is legal).
    void copy_from(reshade::api::device* device, uint64_t depth_handle);
    void destroy(reshade::api::device* device);

    // Stencil view of the same depth resource (DXGI_FORMAT_X32_TYPELESS_G8X24_UINT). The self-ship mask is
    // read from here: ED marks its own ship and cockpit with stencil bit 7. Returns 0 when no depth is available.
    reshade::api::resource_view stencil() const { return stencil_view_; }

private:
    uint64_t handle_ = 0;
    int requested_format_ = 0;  // edrt.cfg's DepthFormat; changes require rebuilding the view
    reshade::api::resource_view view_ = {0};
    reshade::api::resource_view stencil_view_ = {0};
    bool native_ = false;  // view_ was created on the native D3D11 device; destruction goes through Release

    // The native path (completely bypassing ReShade's resource layer: it would realize typeless depth as a typed format)
    void* native_device_ = nullptr;
    void* native_context_ = nullptr;
    void* native_texture_ = nullptr;  // ID3D11Texture2D*, our depth copy
};

// RTV for one resource: cached by resource handle (the handle changes after a resolution/window change).
// The backbuffer and the game scene color each use their own instance.
class RenderTargetViewCache {
public:
    reshade::api::resource_view acquire(reshade::api::device* device, reshade::api::resource target);
    void destroy(reshade::api::device* device);

private:
    uint64_t handle_ = 0;
    reshade::api::resource_view view_ = {0};
};

}  // namespace edrt::gpu
