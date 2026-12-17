#include "resources.hpp"

#include <d3d11.h>
#include <dxgi.h>

#include <edrt/log.hpp>

#include "config.hpp"

namespace edrt::gpu {

namespace {

void destroy_texture(reshade::api::device* device, OwnedTexture& texture) {
    if (device == nullptr) {
        return;
    }
    if (texture.srv.handle != 0) {
        device->destroy_resource_view(texture.srv);
    }
    if (texture.rtv.handle != 0) {
        device->destroy_resource_view(texture.rtv);
    }
    if (texture.resource.handle != 0) {
        device->destroy_resource(texture.resource);
    }
    texture = OwnedTexture{};
}

}  // namespace

OwnedTexture& TextureCache::acquire(reshade::api::device* device, uint32_t width, uint32_t height,
                                    reshade::api::format format) {
    if (device == nullptr || width == 0 || height == 0) {
        return slot_;
    }

    if (slot_.valid() && slot_.width == width && slot_.height == height && slot_.format == format) {
        return slot_;  // reused across frames
    }

    destroy_texture(device, slot_);

    const reshade::api::resource_desc desc(width, height, 1, 1, format, 1, reshade::api::memory_heap::default_,
                                          reshade::api::resource_usage::shader_resource |
                                              reshade::api::resource_usage::render_target);
    if (!device->create_resource(desc, nullptr, reshade::api::resource_usage::shader_resource, &slot_.resource)) {
        edrt_log("EDRT: cannot create %ux%u fmt %u render target", width, height, static_cast<unsigned>(format));
        return slot_;
    }

    if (!device->create_resource_view(slot_.resource, reshade::api::resource_usage::shader_resource,
                                      reshade::api::resource_view_desc(format), &slot_.srv) ||
        !device->create_resource_view(slot_.resource, reshade::api::resource_usage::render_target,
                                      reshade::api::resource_view_desc(format), &slot_.rtv)) {
        edrt_log("EDRT: cannot create views for %ux%u fmt %u", width, height, static_cast<unsigned>(format));
        destroy_texture(device, slot_);
        return slot_;
    }

    slot_.width = width;
    slot_.height = height;
    slot_.format = format;
    edrt_log("EDRT: created %ux%u fmt %u render target", width, height, static_cast<unsigned>(format));
    return slot_;
}

void TextureCache::destroy(reshade::api::device* device) { destroy_texture(device, slot_); }

namespace {

// Native device: prefer taking it from the swapchain's native DXGI object (this is least likely to be a
// wrapper), then device->get_native(), and finally GetDevice() on the command queue's context.
ID3D11Device* resolve_native_device(reshade::api::device* device, void* queue_native,
                                    ID3D11DeviceContext** context, void* swapchain_native) {
    *context = queue_native != nullptr ? reinterpret_cast<ID3D11DeviceContext*>(queue_native) : nullptr;
    if (*context != nullptr) {
        (*context)->AddRef();
    }

    ID3D11Device* native = nullptr;

    if (swapchain_native != nullptr) {
        IDXGISwapChain* swapchain = reinterpret_cast<IDXGISwapChain*>(swapchain_native);
        if (SUCCEEDED(swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&native)))) {
            // got the real device
        } else {
            native = nullptr;
        }
    }

    if (native == nullptr) {
        native = reinterpret_cast<ID3D11Device*>(device->get_native());
    }
    if (native == nullptr && *context != nullptr) {
        (*context)->GetDevice(&native);
    }
    if (*context == nullptr && native != nullptr) {
        native->GetImmediateContext(context);
    }
    return native;
}

ID3D11ShaderResourceView* make_depth_srv(ID3D11Device* device, ID3D11Resource* resource,
                                        DXGI_FORMAT format) {
    if (device == nullptr || resource == nullptr) {
        return nullptr;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {};
    desc.Format = format;
    desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    desc.Texture2D.MipLevels = 1;

    ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(device->CreateShaderResourceView(resource, &desc, &view)) || view == nullptr) {
        return nullptr;
    }
    return view;
}

// Control probe: create an R32_FLOAT color texture and an SRV on the same device.
// Success -> the device itself is fine and the "depth format" was rejected; failure -> the device is a
// wrapper and no view can be built at all.
void probe_colour_srv(ID3D11Device* device) {
    if (device == nullptr) {
        edrt_log("EDRT: colour SRV probe skipped (no native device)");
        return;
    }

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = 4;
    desc.Height = 4;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    ID3D11Texture2D* texture = nullptr;
    HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);
    if (FAILED(hr) || texture == nullptr) {
        edrt_log("EDRT: colour probe texture hr=0x%08x", static_cast<unsigned>(hr));
        return;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
    srv_desc.Format = DXGI_FORMAT_R32_FLOAT;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = 1;

    ID3D11ShaderResourceView* view = nullptr;
    hr = device->CreateShaderResourceView(texture, &srv_desc, &view);
    edrt_log("EDRT: colour SRV probe hr=0x%08x (device %p)", static_cast<unsigned>(hr),
             static_cast<void*>(device));

    if (view != nullptr) {
        view->Release();
    }
    texture->Release();
}

}  // namespace

reshade::api::resource_view DepthViewCache::acquire(reshade::api::device* device, uint64_t depth_handle,
                                                    void* queue_native, void* swapchain_native) {
    if (device == nullptr || depth_handle == 0) {
        return {0};
    }
    const int forced_format = config().depth_format;
    if (view_.handle != 0 && handle_ == depth_handle && requested_format_ == forced_format) {
        return view_;
    }

    destroy(device);
    handle_ = depth_handle;
    requested_format_ = forced_format;

    ID3D11DeviceContext* context = nullptr;
    ID3D11Device* native_device = resolve_native_device(device, queue_native, &context, swapchain_native);
    native_device_ = native_device;
    native_context_ = context;

    static bool logged_device = false;
    if (!logged_device) {
        logged_device = true;
        edrt_log("EDRT: native device=%p context=%p (swapchain %p)", static_cast<void*>(native_device),
                 static_cast<void*>(context), swapchain_native);
        probe_colour_srv(native_device);
    }

    const reshade::api::resource_desc src = device->get_resource_desc(reshade::api::resource{depth_handle});
    auto* game_depth = reinterpret_cast<ID3D11Resource*>(depth_handle);

    // Ask the device which depth view formats it accepts. Only ask when the resource handle changes, to
    // avoid logging every frame. Order matters: 21 = R32_FLOAT_X8X24_TYPELESS is the "read as float"
    // format for the D32S8 depth channel; previously 22 (X32_TYPELESS_G8X24_UINT, the stencil side's X)
    // was mistaken for it -- the view could be created but sampling always returned 0.
    // 46 corresponds to D24S8 depth. 22 is dropped: it can only give 0, and keeping it only makes a failure
    // look like success. DepthFormat=N in edrt.cfg moves a format to the front; change the config to switch
    // formats without a restart.
    DXGI_FORMAT view_formats[5] = {};
    int format_count = 0;
    if (forced_format > 0) {
        view_formats[format_count++] = static_cast<DXGI_FORMAT>(forced_format);
    }
    const DXGI_FORMAT defaults[] = {DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
                                    DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_R32_FLOAT,
                                    DXGI_FORMAT_R32_UINT};
    for (const DXGI_FORMAT format : defaults) {
        if (format_count < 5 && (format_count == 0 || view_formats[0] != format)) {
            view_formats[format_count++] = format;
        }
    }

    static uint64_t probed_for = 0;
    const bool probe = probed_for != depth_handle;
    probed_for = depth_handle;

    // 1) Create the view directly on the game depth
    for (int i = 0; i < format_count; ++i) {
        const DXGI_FORMAT format = view_formats[i];
        if (ID3D11ShaderResourceView* view = make_depth_srv(native_device, game_depth, format)) {
            view_ = reshade::api::resource_view{reinterpret_cast<uint64_t>(view)};
            native_ = true;
            // The self-ship mask lives in stencil: build a second stencil view on the same depth resource
            if (ID3D11ShaderResourceView* stencil =
                    make_depth_srv(native_device, game_depth, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT)) {
                stencil_view_ = reshade::api::resource_view{reinterpret_cast<uint64_t>(stencil)};
                edrt_log("EDRT: stencil view ok");
            }
            if (stencil_view_.handle == 0) {
                edrt_log("EDRT: stencil view FAILED (mask will not work)");
            }
            edrt_log("EDRT: depth view on the game depth (fmt %u)", static_cast<unsigned>(format));
            return view_;
        }
        if (probe) {
            edrt_log("EDRT: game depth SRV fmt %u failed", static_cast<unsigned>(format));
        }
    }

    // 2) Build our own 64-bit typeless depth texture (bypassing ReShade's format mapping) and copy it over
    //    natively every frame. Also try two bind flag variants: SRV only, and SRV+DEPTH_STENCIL (some drivers
    //    require DS binding for depth formats).
    if (native_device != nullptr) {
        const UINT bind_variants[] = {D3D11_BIND_SHADER_RESOURCE,
                                      D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL};

        for (const UINT bind : bind_variants) {
            D3D11_TEXTURE2D_DESC desc = {};
            desc.Width = src.texture.width;
            desc.Height = src.texture.height;
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = bind;

            ID3D11Texture2D* texture = nullptr;
            const HRESULT texture_hr = native_device->CreateTexture2D(&desc, nullptr, &texture);
            if (FAILED(texture_hr) || texture == nullptr) {
                if (probe) {
                    edrt_log("EDRT: CreateTexture2D failed hr=0x%08x (bind 0x%x)",
                             static_cast<unsigned>(texture_hr), bind);
                }
                continue;
            }

            for (int i = 0; i < format_count; ++i) {
        const DXGI_FORMAT format = view_formats[i];
                if (ID3D11ShaderResourceView* view = make_depth_srv(native_device, texture, format)) {
                    view_ = reshade::api::resource_view{reinterpret_cast<uint64_t>(view)};
                    native_ = true;
                    native_texture_ = texture;
                    if (ID3D11ShaderResourceView* stencil =
                            make_depth_srv(native_device, texture, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT)) {
                        stencil_view_ = reshade::api::resource_view{reinterpret_cast<uint64_t>(stencil)};
                edrt_log("EDRT: stencil view ok");
                    }
                    edrt_log("EDRT: depth via own native texture (fmt %u, bind 0x%x, %ux%u)",
                             static_cast<unsigned>(format), bind, desc.Width, desc.Height);
                    return view_;
                }
                if (probe) {
                    edrt_log("EDRT: own texture SRV fmt %u failed (bind 0x%x)",
                             static_cast<unsigned>(format), bind);
                }
            }

            texture->Release();
        }
    } else {
        edrt_log("EDRT: no native D3D11 device, cannot build an own depth texture");
    }

    static uint64_t last_failed = 0;
    if (last_failed != depth_handle) {
        last_failed = depth_handle;
        edrt_log("EDRT: no depth available (fmt %u, %ux%u)", static_cast<unsigned>(src.texture.format),
                 src.texture.width, src.texture.height);
    }
    return view_;
}

void DepthViewCache::copy_from(reshade::api::device*, uint64_t depth_handle) {
    if (native_texture_ == nullptr || native_context_ == nullptr || depth_handle == 0) {
        return;  // no copy needed when the view is built directly on the game depth
    }

    reinterpret_cast<ID3D11DeviceContext*>(native_context_)
        ->CopySubresourceRegion(reinterpret_cast<ID3D11Texture2D*>(native_texture_), 0, 0, 0, 0,
                                reinterpret_cast<ID3D11Resource*>(depth_handle), 0, nullptr);
}

void DepthViewCache::destroy(reshade::api::device* device) {
    if (stencil_view_.handle != 0) {
        reinterpret_cast<ID3D11ShaderResourceView*>(stencil_view_.handle)->Release();
        stencil_view_ = {0};
    }
    if (native_ && view_.handle != 0) {
        reinterpret_cast<ID3D11ShaderResourceView*>(view_.handle)->Release();
    } else if (device != nullptr && view_.handle != 0) {
        device->destroy_resource_view(view_);
    }
    if (native_texture_ != nullptr) {
        reinterpret_cast<ID3D11Texture2D*>(native_texture_)->Release();
    }
    if (native_context_ != nullptr) {
        reinterpret_cast<ID3D11DeviceContext*>(native_context_)->Release();
    }

    view_ = {0};
    native_texture_ = nullptr;
    native_context_ = nullptr;
    native_device_ = nullptr;
    native_ = false;
    handle_ = 0;
}

reshade::api::resource_view RenderTargetViewCache::acquire(reshade::api::device* device,
                                                           reshade::api::resource target) {
    if (device == nullptr || target.handle == 0) {
        return {0};
    }
    if (view_.handle != 0 && handle_ == target.handle) {
        return view_;
    }

    destroy(device);

    const reshade::api::resource_desc desc = device->get_resource_desc(target);
    if (!device->create_resource_view(target, reshade::api::resource_usage::render_target,
                                      reshade::api::resource_view_desc(desc.texture.format), &view_)) {
        view_ = {0};
        edrt_log("EDRT: cannot create render target view %016llx", static_cast<unsigned long long>(target.handle));
        return view_;
    }

    handle_ = target.handle;
    return view_;
}

void RenderTargetViewCache::destroy(reshade::api::device* device) {
    if (device != nullptr && view_.handle != 0) {
        device->destroy_resource_view(view_);
    }
    view_ = {0};
    handle_ = 0;
}

}  // namespace edrt::gpu
