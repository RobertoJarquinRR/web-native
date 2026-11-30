/*
 * layers.c - viewport-sized offscreen targets for group layers.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

void wn_d3d11_release_layer_targets(WnD3D11 *gpu)
{
    int i;
    for (i = 0; i < gpu->layer_target_count; ++i) {
        wn_d3d11_release((IUnknown *)gpu->layer_targets[i].srv);
        wn_d3d11_release((IUnknown *)gpu->layer_targets[i].rtv);
        wn_d3d11_release((IUnknown *)gpu->layer_targets[i].texture);
    }
    wn_free_(gpu->layer_targets);
    gpu->layer_targets = NULL;
    gpu->layer_target_count = 0;
}

/* Lazily creates the viewport-sized RGBA8 target for nesting index `depth`.
 * A resize releases the pool; the next render recreates only the depths the
 * page actually nests. */
int wn_d3d11_ensure_layer_target(WnD3D11 *gpu, int depth)
{
    WnD3D11LayerTarget *target;
    D3D11_TEXTURE2D_DESC desc;
    HRESULT hr;

    if (depth < 0 || depth >= WN_MAX_PAINT_LAYER_DEPTH) {
        wn_d3d11_set_error(gpu, "layer depth %d exceeds %d", depth, WN_MAX_PAINT_LAYER_DEPTH);
        return 1;
    }
    if (depth >= gpu->layer_target_count) {
        int capacity = gpu->layer_target_count > 0 ? gpu->layer_target_count : 4;
        WnD3D11LayerTarget *grown;
        while (capacity <= depth) {
            capacity *= 2;
        }
        grown = (WnD3D11LayerTarget *)realloc(
            gpu->layer_targets, (size_t)capacity * sizeof(WnD3D11LayerTarget));
        if (grown == NULL) {
            wn_d3d11_set_error(gpu, "out of memory for layer targets");
            return 1;
        }
        memset(grown + gpu->layer_target_count, 0,
               (size_t)(capacity - gpu->layer_target_count) * sizeof(*grown));
        gpu->layer_targets = grown;
        gpu->layer_target_count = capacity;
    }
    target = &gpu->layer_targets[depth];
    if (target->texture != NULL) {
        return 0;
    }
    memset(&desc, 0, sizeof(desc));
    desc.Width = (UINT)(gpu->width > 0 ? gpu->width : 1);
    desc.Height = (UINT)(gpu->height > 0 ? gpu->height : 1);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    hr = gpu->device->lpVtbl->CreateTexture2D(gpu->device, &desc, NULL,
                                              &target->texture);
    if (FAILED(hr) || target->texture == NULL) {
        wn_d3d11_set_error(gpu, "layer CreateTexture2D(%dx%d) failed (hr=0x%08lX)",
                  gpu->width, gpu->height, (unsigned long)hr);
        return 1;
    }
    hr = gpu->device->lpVtbl->CreateRenderTargetView(
        gpu->device, (ID3D11Resource *)target->texture, NULL, &target->rtv);
    if (FAILED(hr) || target->rtv == NULL) {
        wn_d3d11_set_error(gpu, "layer CreateRenderTargetView failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    hr = gpu->device->lpVtbl->CreateShaderResourceView(
        gpu->device, (ID3D11Resource *)target->texture, NULL, &target->srv);
    if (FAILED(hr) || target->srv == NULL) {
        wn_d3d11_set_error(gpu, "layer CreateShaderResourceView failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    return 0;
}
