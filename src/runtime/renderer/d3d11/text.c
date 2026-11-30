/*
 * text.c - glyph atlas texture upload.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

/* --------------------------------------------------------------- textures */

int wn_d3d11_upload_atlas(WnD3D11 *gpu, const wn_atlas_view *atlas)
{
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA initial;
    ID3D11Texture2D *texture = NULL;
    ID3D11ShaderResourceView *view = NULL;
    HRESULT hr;

    if (atlas == NULL || atlas->pixels == NULL || atlas->width <= 0 || atlas->height <= 0) {
        return 0;
    }
    if (gpu->atlas_texture != NULL && gpu->atlas_ptr == atlas->pixels && gpu->atlas_serial == atlas->serial &&
        gpu->atlas_width == atlas->width && gpu->atlas_height == atlas->height) {
        return 0;
    }

    memset(&desc, 0, sizeof(desc));
    desc.Width = (UINT)atlas->width;
    desc.Height = (UINT)atlas->height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    memset(&initial, 0, sizeof(initial));
    initial.pSysMem = atlas->pixels;
    initial.SysMemPitch = (UINT)atlas->width;
    initial.SysMemSlicePitch = (UINT)(atlas->width * atlas->height);

    hr = gpu->device->lpVtbl->CreateTexture2D(gpu->device, &desc, &initial, &texture);
    if (FAILED(hr) || texture == NULL) {
        wn_d3d11_set_error(gpu, "glyph atlas texture creation failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    hr = gpu->device->lpVtbl->CreateShaderResourceView(gpu->device,
                                                       (ID3D11Resource *)texture, NULL, &view);
    if (FAILED(hr) || view == NULL) {
        wn_d3d11_set_error(gpu, "glyph atlas SRV creation failed (hr=0x%08lX)", (unsigned long)hr);
        texture->lpVtbl->Release(texture);
        return 1;
    }
    wn_d3d11_release((IUnknown *)gpu->atlas_view);
    wn_d3d11_release((IUnknown *)gpu->atlas_texture);
    gpu->atlas_texture = texture;
    gpu->atlas_view = view;
    gpu->atlas_width = atlas->width;
    gpu->atlas_height = atlas->height;
    gpu->atlas_ptr = atlas->pixels;
    gpu->atlas_serial = atlas->serial;
    return 0;
}
