/*
 * device.c - D3D11 device, swapchain/render target, frame buffers.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

/* ------------------------------------------------------------- swapchain */

int wn_d3d11_create_render_target(WnD3D11 *gpu)
{
    HRESULT hr;
    ID3D11Texture2D *backbuffer = NULL;
    ID3D11RenderTargetView *rtv = NULL;

    if (gpu->offscreen) {
        D3D11_TEXTURE2D_DESC desc;
        memset(&desc, 0, sizeof(desc));
        desc.Width = (UINT)(gpu->width > 0 ? gpu->width : 1);
        desc.Height = (UINT)(gpu->height > 0 ? gpu->height : 1);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        hr = gpu->device->lpVtbl->CreateTexture2D(gpu->device, &desc, NULL, &backbuffer);
        if (FAILED(hr) || backbuffer == NULL) {
            wn_d3d11_set_error(gpu, "offscreen CreateTexture2D failed (hr=0x%08lX)",
                      (unsigned long)hr);
            return 1;
        }
        hr = gpu->device->lpVtbl->CreateRenderTargetView(
            gpu->device, (ID3D11Resource *)backbuffer, NULL, &rtv);
        if (FAILED(hr) || rtv == NULL) {
            wn_d3d11_set_error(gpu, "offscreen CreateRenderTargetView failed (hr=0x%08lX)",
                      (unsigned long)hr);
            backbuffer->lpVtbl->Release(backbuffer);
            return 1;
        }
        wn_d3d11_release((IUnknown *)gpu->rtv);
        wn_d3d11_release((IUnknown *)gpu->backbuffer);
        gpu->backbuffer = backbuffer;
        gpu->rtv = rtv;
        return 0;
    }

    if (gpu->swapchain == NULL) {
        return 1;
    }
    hr = gpu->swapchain->lpVtbl->GetBuffer(gpu->swapchain, 0, &IID_ID3D11Texture2D,
                                          (void **)&backbuffer);
    if (FAILED(hr) || backbuffer == NULL) {
        wn_d3d11_set_error(gpu, "IDXGISwapChain::GetBuffer(0) failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    hr = gpu->device->lpVtbl->CreateRenderTargetView(gpu->device, (ID3D11Resource *)backbuffer,
                                                     NULL, &rtv);
    if (FAILED(hr) || rtv == NULL) {
        wn_d3d11_set_error(gpu, "CreateRenderTargetView failed (hr=0x%08lX)", (unsigned long)hr);
        backbuffer->lpVtbl->Release(backbuffer);
        return 1;
    }
    wn_d3d11_release((IUnknown *)gpu->rtv);
    wn_d3d11_release((IUnknown *)gpu->backbuffer);
    gpu->backbuffer = backbuffer;
    gpu->rtv = rtv;
    return 0;
}

static void fill_adapter_name(WnD3D11 *gpu)
{
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter1 *adapter = NULL;
    DXGI_ADAPTER_DESC1 desc;
    HRESULT hr;

    if (gpu == NULL || gpu->device == NULL || gpu->info.device[0] != '\0') {
        return;
    }
    hr = gpu->device->lpVtbl->QueryInterface(gpu->device, &IID_IDXGIDevice,
                                             (void **)&dxgi_device);
    if (FAILED(hr) || dxgi_device == NULL) {
        return;
    }
    hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, (IDXGIAdapter **)&adapter);
    dxgi_device->lpVtbl->Release(dxgi_device);
    if (FAILED(hr) || adapter == NULL) {
        return;
    }
    memset(&desc, 0, sizeof(desc));
    if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &desc))) {
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, gpu->info.device,
                            (int)sizeof(gpu->info.device), NULL, NULL);
        gpu->info.device[sizeof(gpu->info.device) - 1] = '\0';
    }
    adapter->lpVtbl->Release(adapter);
}

static int create_swapchain(WnD3D11 *gpu, void *handle, int width, int height)
{
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter1 *adapter = NULL;
    IDXGIFactory1 *factory1 = NULL;
    IDXGIFactory2 *factory2 = NULL;
    DXGI_ADAPTER_DESC1 desc;
    DXGI_SWAP_CHAIN_DESC1 desc1;
    DXGI_SWAP_CHAIN_DESC desc0;
    HRESULT hr;

    memset(&desc, 0, sizeof(desc));
    hr = gpu->device->lpVtbl->QueryInterface(gpu->device, &IID_IDXGIDevice,
                                             (void **)&dxgi_device);
    if (FAILED(hr) || dxgi_device == NULL) {
        wn_d3d11_set_error(gpu, "ID3D11Device -> IDXGIDevice failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, (IDXGIAdapter **)&adapter);
    dxgi_device->lpVtbl->Release(dxgi_device);
    dxgi_device = NULL;
    if (FAILED(hr) || adapter == NULL) {
        wn_d3d11_set_error(gpu, "IDXGIDevice::GetAdapter failed (hr=0x%08lX)", (unsigned long)hr);
        return 1;
    }
    if (SUCCEEDED(adapter->lpVtbl->GetDesc1(adapter, &desc))) {
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, gpu->info.device,
                            (int)sizeof(gpu->info.device), NULL, NULL);
        gpu->info.device[sizeof(gpu->info.device) - 1] = '\0';
    }
    /* Keep both factories: factory2 for the flip model and factory1 for the
     * classic fallback if flip creation is rejected at runtime. */
    hr = adapter->lpVtbl->GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory2);
    if (FAILED(hr)) {
        factory2 = NULL;
    }
    hr = adapter->lpVtbl->GetParent(adapter, &IID_IDXGIFactory1, (void **)&factory1);
    if (FAILED(hr)) {
        factory1 = NULL;
    }
    adapter->lpVtbl->Release(adapter);
    if (factory1 == NULL && factory2 == NULL) {
        wn_d3d11_set_error(gpu, "IDXGIAdapter::GetParent(IDXGIFactory) failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }

    gpu->format = DXGI_FORMAT_B8G8R8A8_UNORM;
    memset(&desc1, 0, sizeof(desc1));
    desc1.Width = (UINT)(width > 0 ? width : 1);
    desc1.Height = (UINT)(height > 0 ? height : 1);
    desc1.Format = gpu->format;
    desc1.Stereo = FALSE;
    desc1.SampleDesc.Count = 1;
    desc1.SampleDesc.Quality = 0;
    desc1.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc1.BufferCount = 2;
    desc1.Scaling = DXGI_SCALING_STRETCH;
    desc1.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc1.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc1.Flags = 0;
    gpu->swapchain_flags = desc1.Flags;

    if (factory2 != NULL) {
        hr = factory2->lpVtbl->CreateSwapChainForHwnd(factory2, (IUnknown *)gpu->device,
                                                     (HWND)handle, &desc1, NULL, NULL,
                                                     &gpu->swapchain);
        if (SUCCEEDED(hr) && gpu->swapchain != NULL) {
            gpu->flip_model = 1;
            /* The display period must come from the panel mode, not from our
             * own presents: GetFrameStatistics measures what we submitted, so
             * pacing the loop by it would feed back into itself. */
            {
                IDXGIOutput *output = NULL;
                DXGI_OUTPUT_DESC output_desc;
                DEVMODEW mode;
                if (SUCCEEDED(gpu->swapchain->lpVtbl->GetContainingOutput(
                        gpu->swapchain, &output)) &&
                    output != NULL) {
                    memset(&output_desc, 0, sizeof(output_desc));
                    memset(&mode, 0, sizeof(mode));
                    mode.dmSize = sizeof(mode);
                    if (SUCCEEDED(output->lpVtbl->GetDesc(output,
                                                          &output_desc)) &&
                        EnumDisplaySettingsW(output_desc.DeviceName,
                                             ENUM_CURRENT_SETTINGS, &mode) &&
                        mode.dmDisplayFrequency >= 20 &&
                        mode.dmDisplayFrequency <= 240) {
                        gpu->display_period_ms =
                            1000.0 / (double)mode.dmDisplayFrequency;
                    }
                    output->lpVtbl->Release(output);
                }
            }
        } else {
            gpu->swapchain = NULL;
        }
        factory2->lpVtbl->MakeWindowAssociation(factory2, (HWND)handle,
                                                DXGI_MWA_NO_ALT_ENTER);
        factory2->lpVtbl->Release(factory2);
    }
    if (gpu->swapchain != NULL && factory1 != NULL) {
        factory1->lpVtbl->Release(factory1);
        factory1 = NULL;
    }

    if (gpu->swapchain == NULL) {
        if (factory1 == NULL) {
            wn_d3d11_set_error(gpu, "flip-model swapchain creation failed (hr=0x%08lX)",
                      (unsigned long)hr);
            return 1;
        }
        memset(&desc0, 0, sizeof(desc0));
        desc0.BufferDesc.Width = (UINT)(width > 0 ? width : 1);
        desc0.BufferDesc.Height = (UINT)(height > 0 ? height : 1);
        desc0.BufferDesc.Format = gpu->format;
        desc0.SampleDesc.Count = 1;
        desc0.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc0.BufferCount = 1;
        desc0.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        desc0.Windowed = TRUE;
        hr = factory1->lpVtbl->CreateSwapChain(factory1, (IUnknown *)gpu->device, &desc0,
                                               (IDXGISwapChain **)&gpu->swapchain);
        factory1->lpVtbl->MakeWindowAssociation(factory1, (HWND)handle,
                                                DXGI_MWA_NO_ALT_ENTER);
        factory1->lpVtbl->Release(factory1);
        if (FAILED(hr) || gpu->swapchain == NULL) {
            wn_d3d11_set_error(gpu, "CreateSwapChain failed (hr=0x%08lX)", (unsigned long)hr);
            return 1;
        }
        gpu->flip_model = 0;
    }

    gpu->width = width > 0 ? width : 1;
    gpu->height = height > 0 ? height : 1;
    gpu->info.width = gpu->width;
    gpu->info.height = gpu->height;
    gpu->info.format = (int)gpu->format;
    return wn_d3d11_create_render_target(gpu);
}

/* ---------------------------------------------------------------- buffers */

int wn_d3d11_ensure_buffer(WnD3D11 *gpu, ID3D11Buffer **buffer, UINT *capacity, size_t needed)
{
    D3D11_BUFFER_DESC desc;
    ID3D11Buffer *created = NULL;
    UINT size;
    HRESULT hr;

    if (*buffer != NULL && (size_t)*capacity >= needed) {
        return 0;
    }
    size = (UINT)((needed + 255u) & ~(size_t)255u);
    if (size < 1024u) {
        size = 1024u;
    }
    memset(&desc, 0, sizeof(desc));
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.ByteWidth = size;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = gpu->device->lpVtbl->CreateBuffer(gpu->device, &desc, NULL, &created);
    if (FAILED(hr) || created == NULL) {
        wn_d3d11_set_error(gpu, "vertex buffer creation failed (hr=0x%08lX)", (unsigned long)hr);
        return 1;
    }
    wn_d3d11_release((IUnknown *)*buffer);
    *buffer = created;
    *capacity = size;
    return 0;
}

int wn_d3d11_upload_vertices(WnD3D11 *gpu, ID3D11Buffer *buffer, const void *data,
                           size_t bytes)
{
    D3D11_MAPPED_SUBRESOURCE mapped;
    HRESULT hr;
    if (bytes == 0) {
        return 0;
    }
    hr = gpu->context->lpVtbl->Map(gpu->context, (ID3D11Resource *)buffer, 0,
                                   D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "Map(vertex buffer) failed (hr=0x%08lX)", (unsigned long)hr);
        return 1;
    }
    memcpy(mapped.pData, data, bytes);
    gpu->context->lpVtbl->Unmap(gpu->context, (ID3D11Resource *)buffer, 0);
    return 0;
}

/* ------------------------------------------------------------- vtable ops */

int wn_d3d11_init(void **out, const wn_surface_desc *surface, int width, int height)
{
    WnD3D11 *gpu;
    D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL got_level = D3D_FEATURE_LEVEL_10_0;
    D3D11_SAMPLER_DESC sampler_desc;
    D3D11_BLEND_DESC blend_desc;
    D3D11_BUFFER_DESC buffer_desc;
    D3D11_RASTERIZER_DESC raster_desc;
    UINT base_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    UINT create_flags = base_flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    const char *capture;
    const char *capture_frame;
    HRESULT hr;

    if (out == NULL) {
        return 1;
    }
    *out = NULL;
    if (surface == NULL ||
        (surface->kind != WN_SURFACE_HWND && surface->kind != WN_SURFACE_OFFSCREEN) ||
        (surface->kind == WN_SURFACE_HWND && surface->handle == NULL)) {
        fprintf(stderr, "renderer: d3d11 init needs an HWND or offscreen surface\n");
        return 1;
    }
    gpu = (WnD3D11 *)calloc(1, sizeof(*gpu));
    if (gpu == NULL) {
        return 1;
    }
    gpu->width = width > 0 ? width : 1;
    gpu->height = height > 0 ? height : 1;
    gpu->offscreen = surface->kind == WN_SURFACE_OFFSCREEN ? 1 : 0;
    gpu->info.width = gpu->width;
    gpu->info.height = gpu->height;
    gpu->capture_frame = 1;
    gpu->image_cache_budget = wn_d3d11_image_cache_budget_bytes();

    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    gpu->com_initialized = SUCCEEDED(hr) ? 1 : 0;

    /* VIDEO_SUPPORT is required by the D3D11 video APIs used for D3D11VA
     * import. A driver that rejects the flag still gets a renderer, just
     * without the native path. */
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, create_flags,
                           levels, (UINT)(sizeof(levels) / sizeof(levels[0])),
                           D3D11_SDK_VERSION, &gpu->device, &got_level,
                           &gpu->context);
    if (hr == E_INVALIDARG) {
        /* Windows 7 without the 11.1 runtime rejects the 11_1 entry. */
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, create_flags,
                               levels + 1,
                               (UINT)(sizeof(levels) / sizeof(levels[0])) - 1u,
                               D3D11_SDK_VERSION, &gpu->device, &got_level,
                               &gpu->context);
    }
    if (FAILED(hr) && create_flags != base_flags) {
        create_flags = base_flags;
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, create_flags,
                               levels, (UINT)(sizeof(levels) / sizeof(levels[0])),
                               D3D11_SDK_VERSION, &gpu->device, &got_level,
                               &gpu->context);
        if (hr == E_INVALIDARG) {
            hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                   create_flags, levels + 1,
                                   (UINT)(sizeof(levels) / sizeof(levels[0])) - 1u,
                                   D3D11_SDK_VERSION, &gpu->device, &got_level,
                                   &gpu->context);
        }
    }
    if (SUCCEEDED(hr)) {
        gpu->driver_hardware = 1;
    } else {
        fprintf(stderr, "renderer: D3D11 hardware device failed (hr=0x%08lX); "
                        "falling back to WARP\n", (unsigned long)hr);
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, base_flags,
                               levels, (UINT)(sizeof(levels) / sizeof(levels[0])),
                               D3D11_SDK_VERSION, &gpu->device, &got_level,
                               &gpu->context);
        if (hr == E_INVALIDARG) {
            hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, base_flags,
                                   levels + 1,
                                   (UINT)(sizeof(levels) / sizeof(levels[0])) - 1u,
                                   D3D11_SDK_VERSION, &gpu->device, &got_level,
                                   &gpu->context);
        }
        if (FAILED(hr) || gpu->device == NULL || gpu->context == NULL) {
            fprintf(stderr, "renderer: D3D11 WARP device failed (hr=0x%08lX)\n",
                    (unsigned long)hr);
            goto fail;
        }
    }
    gpu->feature_level = got_level;
    snprintf(gpu->info.backend, sizeof(gpu->info.backend), "%s", "D3D11");
    fill_adapter_name(gpu);

    if (gpu->offscreen) {
        if (wn_d3d11_create_render_target(gpu) != 0) {
            goto fail;
        }
    } else if (create_swapchain(gpu, surface->handle, gpu->width, gpu->height) != 0) {
        goto fail;
    }

    memset(&sampler_desc, 0, sizeof(sampler_desc));
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler_desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = gpu->device->lpVtbl->CreateSamplerState(gpu->device, &sampler_desc,
                                                 &gpu->sampler);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "CreateSamplerState failed (hr=0x%08lX)", (unsigned long)hr);
        goto fail;
    }

    memset(&blend_desc, 0, sizeof(blend_desc));
    blend_desc.AlphaToCoverageEnable = FALSE;
    blend_desc.IndependentBlendEnable = FALSE;
    blend_desc.RenderTarget[0].BlendEnable = TRUE;
    blend_desc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend_desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend_desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend_desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = gpu->device->lpVtbl->CreateBlendState(gpu->device, &blend_desc, &gpu->blend);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "CreateBlendState failed (hr=0x%08lX)", (unsigned long)hr);
        goto fail;
    }

    /* Layer composite: the shader outputs premultiplied rgb*opacity, so the
     * blend is ONE / INV_SRC_ALPHA (normal straight-alpha would multiply the
     * alpha twice). */
    memset(&blend_desc, 0, sizeof(blend_desc));
    blend_desc.AlphaToCoverageEnable = FALSE;
    blend_desc.IndependentBlendEnable = FALSE;
    blend_desc.RenderTarget[0].BlendEnable = TRUE;
    blend_desc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend_desc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend_desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend_desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    hr = gpu->device->lpVtbl->CreateBlendState(gpu->device, &blend_desc,
                                               &gpu->composite_blend);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "composite CreateBlendState failed (hr=0x%08lX)",
                  (unsigned long)hr);
        goto fail;
    }

    memset(&buffer_desc, 0, sizeof(buffer_desc));
    buffer_desc.ByteWidth = 16;
    buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = gpu->device->lpVtbl->CreateBuffer(gpu->device, &buffer_desc, NULL,
                                           &gpu->composite_params);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "composite CreateBuffer failed (hr=0x%08lX)",
                  (unsigned long)hr);
        goto fail;
    }

    /* E5c video constants: 5 float4 rows (matrix, offsets, crop). */
    memset(&buffer_desc, 0, sizeof(buffer_desc));
    buffer_desc.ByteWidth = 80;
    buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = gpu->device->lpVtbl->CreateBuffer(gpu->device, &buffer_desc, NULL,
                                           &gpu->video_params);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "video CreateBuffer failed (hr=0x%08lX)",
                  (unsigned long)hr);
        goto fail;
    }

    /* Blob v10 gradient constants: 2 float4 rows plus 8 rows of stop
     * positions and 8 rows of stop colours (288 bytes). */
    memset(&buffer_desc, 0, sizeof(buffer_desc));
    buffer_desc.ByteWidth = WN_D3D11_GRADIENT_PARAMS_BYTES;
    buffer_desc.Usage = D3D11_USAGE_DYNAMIC;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = gpu->device->lpVtbl->CreateBuffer(gpu->device, &buffer_desc, NULL,
                                           &gpu->gradient_params);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "gradient CreateBuffer failed (hr=0x%08lX)",
                  (unsigned long)hr);
        goto fail;
    }

    memset(&raster_desc, 0, sizeof(raster_desc));
    raster_desc.FillMode = D3D11_FILL_SOLID;
    raster_desc.CullMode = D3D11_CULL_NONE;
    raster_desc.FrontCounterClockwise = FALSE;
    raster_desc.DepthClipEnable = TRUE;
    raster_desc.ScissorEnable = TRUE;
    raster_desc.MultisampleEnable = FALSE;
    raster_desc.AntialiasedLineEnable = FALSE;
    hr = gpu->device->lpVtbl->CreateRasterizerState(gpu->device, &raster_desc,
                                                    &gpu->raster);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "CreateRasterizerState failed (hr=0x%08lX)", (unsigned long)hr);
        goto fail;
    }

    if (wn_d3d11_create_pipelines(gpu) != 0) {
        goto fail;
    }
    /* D3D11VA import needs the video device/context; without them the sink
     * advertises no native kind and playback stays on software NV12/P010. */
    if (SUCCEEDED(gpu->device->lpVtbl->QueryInterface(
            gpu->device, &IID_ID3D11VideoDevice, (void **)&gpu->video_device)) &&
        SUCCEEDED(gpu->context->lpVtbl->QueryInterface(
            gpu->context, &IID_ID3D11VideoContext,
            (void **)&gpu->video_context))) {
        /* Both interfaces are required together. */
    } else {
        wn_d3d11_release((IUnknown *)gpu->video_device);
        wn_d3d11_release((IUnknown *)gpu->video_context);
        gpu->video_device = NULL;
        gpu->video_context = NULL;
    }
    if (wn_d3d11_ensure_buffer(gpu, &gpu->solid_buffer, &gpu->solid_capacity, 1024) != 0 ||
        wn_d3d11_ensure_buffer(gpu, &gpu->text_buffer, &gpu->text_capacity, 1024) != 0 ||
        wn_d3d11_ensure_buffer(gpu, &gpu->image_buffer, &gpu->image_capacity, 1024) != 0) {
        goto fail;
    }

    capture = getenv("WN_CAPTURE");
    if (capture != NULL && capture[0] != '\0') {
        snprintf(gpu->capture_path, sizeof(gpu->capture_path), "%s", capture);
        capture_frame = getenv("WN_CAPTURE_FRAME");
        if (capture_frame != NULL && capture_frame[0] != '\0') {
            int parsed = atoi(capture_frame);
            if (parsed > 0) {
                gpu->capture_frame = parsed;
            }
        }
    }

    printf("renderer: backend=%s device=%s driver=%s feature_level=0x%04X "
           "swapchain=%s\n",
           gpu->info.backend,
           gpu->info.device[0] != '\0' ? gpu->info.device : "(unknown)",
           gpu->driver_hardware ? "hardware" : "warp",
           (unsigned)got_level,
           gpu->offscreen ? "offscreen" : (gpu->flip_model ? "flip-discard" : "discard"));
    fflush(stdout);

    *out = gpu;
    return 0;

fail:
    if (gpu->error[0] != '\0') {
        fprintf(stderr, "renderer: d3d11 init failed: %s\n", gpu->error);
    }
    /* Release everything allocated so far; *out stays NULL. */
    {
        int i;
        if (gpu->gradient_params != NULL) gpu->gradient_params->lpVtbl->Release(gpu->gradient_params);
        if (gpu->gradient_ps != NULL) gpu->gradient_ps->lpVtbl->Release(gpu->gradient_ps);
        if (gpu->video_params != NULL) gpu->video_params->lpVtbl->Release(gpu->video_params);
        if (gpu->video_layout != NULL) gpu->video_layout->lpVtbl->Release(gpu->video_layout);
        if (gpu->video_yuv_ps != NULL) gpu->video_yuv_ps->lpVtbl->Release(gpu->video_yuv_ps);
        if (gpu->video_rgba_ps != NULL) gpu->video_rgba_ps->lpVtbl->Release(gpu->video_rgba_ps);
        if (gpu->video_vs != NULL) gpu->video_vs->lpVtbl->Release(gpu->video_vs);
        if (gpu->vp != NULL) gpu->vp->lpVtbl->Release(gpu->vp);
        if (gpu->vp_enum != NULL) gpu->vp_enum->lpVtbl->Release(gpu->vp_enum);
        if (gpu->video_context != NULL) gpu->video_context->lpVtbl->Release(gpu->video_context);
        if (gpu->video_device != NULL) gpu->video_device->lpVtbl->Release(gpu->video_device);
        if (gpu->composite_params != NULL) gpu->composite_params->lpVtbl->Release(gpu->composite_params);
        if (gpu->composite_blend != NULL) gpu->composite_blend->lpVtbl->Release(gpu->composite_blend);
        if (gpu->composite_ps != NULL) gpu->composite_ps->lpVtbl->Release(gpu->composite_ps);
        if (gpu->composite_vs != NULL) gpu->composite_vs->lpVtbl->Release(gpu->composite_vs);
        if (gpu->solid_buffer != NULL) gpu->solid_buffer->lpVtbl->Release(gpu->solid_buffer);
        if (gpu->text_buffer != NULL) gpu->text_buffer->lpVtbl->Release(gpu->text_buffer);
        if (gpu->image_buffer != NULL) gpu->image_buffer->lpVtbl->Release(gpu->image_buffer);
        for (i = 0; i < gpu->image_count; ++i) {
            wn_d3d11_release_image_entry(&gpu->images[i]);
        }
        wn_free_(gpu->images);
        if (gpu->wic != NULL) gpu->wic->lpVtbl->Release(gpu->wic);
        if (gpu->raster != NULL) gpu->raster->lpVtbl->Release(gpu->raster);
        if (gpu->blend != NULL) gpu->blend->lpVtbl->Release(gpu->blend);
        if (gpu->sampler != NULL) gpu->sampler->lpVtbl->Release(gpu->sampler);
        if (gpu->atlas_view != NULL) gpu->atlas_view->lpVtbl->Release(gpu->atlas_view);
        if (gpu->atlas_texture != NULL) gpu->atlas_texture->lpVtbl->Release(gpu->atlas_texture);
        if (gpu->image_layout != NULL) gpu->image_layout->lpVtbl->Release(gpu->image_layout);
        if (gpu->image_ps != NULL) gpu->image_ps->lpVtbl->Release(gpu->image_ps);
        if (gpu->image_vs != NULL) gpu->image_vs->lpVtbl->Release(gpu->image_vs);
        if (gpu->text_layout != NULL) gpu->text_layout->lpVtbl->Release(gpu->text_layout);
        if (gpu->text_ps != NULL) gpu->text_ps->lpVtbl->Release(gpu->text_ps);
        if (gpu->text_vs != NULL) gpu->text_vs->lpVtbl->Release(gpu->text_vs);
        if (gpu->solid_layout != NULL) gpu->solid_layout->lpVtbl->Release(gpu->solid_layout);
        if (gpu->solid_ps != NULL) gpu->solid_ps->lpVtbl->Release(gpu->solid_ps);
        if (gpu->solid_vs != NULL) gpu->solid_vs->lpVtbl->Release(gpu->solid_vs);
        if (gpu->rtv != NULL) gpu->rtv->lpVtbl->Release(gpu->rtv);
        if (gpu->backbuffer != NULL) gpu->backbuffer->lpVtbl->Release(gpu->backbuffer);
        if (gpu->swapchain != NULL) gpu->swapchain->lpVtbl->Release(gpu->swapchain);
        if (gpu->context != NULL) gpu->context->lpVtbl->Release(gpu->context);
        if (gpu->device != NULL) gpu->device->lpVtbl->Release(gpu->device);
        if (gpu->com_initialized) CoUninitialize();
        free(gpu);
    }
    return 1;
}

void wn_d3d11_resize(void *context, int width, int height)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    int old_width;
    int old_height;
    UINT old_flags;
    HRESULT hr;

    if (gpu == NULL) {
        return;
    }
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (gpu->width == width && gpu->height == height && gpu->rtv != NULL) {
        return;
    }
    /* Capture before overwriting: the ResizeBuffers failure path restores these. */
    old_width = gpu->width;
    old_height = gpu->height;
    old_flags = gpu->swapchain_flags;
    gpu->width = width;
    gpu->height = height;
    gpu->info.width = width;
    gpu->info.height = height;
    /* Layer targets are viewport-sized; drop them and recreate lazily. */
    wn_d3d11_release_layer_targets(gpu);
    if (gpu->offscreen) {
        wn_d3d11_release((IUnknown *)gpu->rtv);
        gpu->rtv = NULL;
        wn_d3d11_release((IUnknown *)gpu->backbuffer);
        gpu->backbuffer = NULL;
        (void)wn_d3d11_create_render_target(gpu);
        return;
    }
    if (gpu->swapchain == NULL) {
        return;
    }

    {
        wn_d3d11_release((IUnknown *)gpu->rtv);
        gpu->rtv = NULL;
        wn_d3d11_release((IUnknown *)gpu->backbuffer);
        gpu->backbuffer = NULL;

        hr = gpu->swapchain->lpVtbl->ResizeBuffers(gpu->swapchain, 0, (UINT)width,
                                                   (UINT)height, DXGI_FORMAT_UNKNOWN,
                                                   old_flags);
        if (FAILED(hr)) {
            wn_d3d11_set_error(gpu, "ResizeBuffers(%dx%d) failed (hr=0x%08lX)", width, height,
                      (unsigned long)hr);
            /* The swapchain kept its old buffers: restore the last valid state
             * and reacquire its backbuffer/RTV so rendering can continue. */
            gpu->width = old_width;
            gpu->height = old_height;
            gpu->info.width = old_width;
            gpu->info.height = old_height;
            gpu->swapchain_flags = old_flags;
            if (wn_d3d11_create_render_target(gpu) != 0) {
                gpu->info.width = 0;
                gpu->info.height = 0;
            }
            return;
        }
    }
    (void)wn_d3d11_create_render_target(gpu);
}
