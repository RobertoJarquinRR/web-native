/*
 * images.c - WIC decode and the LRU image texture cache.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

static int decode_image_rgba(WnD3D11 *gpu, const char *path, unsigned char **pixels_out,
                             int *width_out, int *height_out)
{
    wchar_t wide[1024];
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    UINT width = 0;
    UINT height = 0;
    unsigned char *pixels = NULL;
    HRESULT hr;

    *pixels_out = NULL;
    *width_out = 0;
    *height_out = 0;
    if (gpu->wic == NULL) {
        hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                              &IID_IWICImagingFactory, (void **)&gpu->wic);
        if (FAILED(hr) || gpu->wic == NULL) {
            wn_d3d11_set_error(gpu, "WIC factory creation failed (hr=0x%08lX)", (unsigned long)hr);
            return 1;
        }
    }
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide,
                            (int)(sizeof(wide) / sizeof(wide[0]))) <= 0) {
        wn_d3d11_set_error(gpu, "image path is not valid UTF-8: %s", path);
        return 1;
    }
    hr = gpu->wic->lpVtbl->CreateDecoderFromFilename(
        gpu->wic, wide, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (FAILED(hr) || decoder == NULL) {
        wn_d3d11_set_error(gpu, "cannot decode image '%s' (hr=0x%08lX)", path, (unsigned long)hr);
        return 1;
    }
    hr = decoder->lpVtbl->GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || frame == NULL) {
        wn_d3d11_set_error(gpu, "image '%s' has no frame 0 (hr=0x%08lX)", path,
                  (unsigned long)hr);
        goto fail;
    }
    hr = frame->lpVtbl->GetSize(frame, &width, &height);
    if (FAILED(hr) || width == 0 || height == 0 || width > 16384 || height > 16384) {
        wn_d3d11_set_error(gpu, "image '%s' has invalid size %ux%u", path, width, height);
        goto fail;
    }
    hr = gpu->wic->lpVtbl->CreateFormatConverter(gpu->wic, &converter);
    if (FAILED(hr) || converter == NULL) {
        wn_d3d11_set_error(gpu, "WIC converter creation failed for '%s'", path);
        goto fail;
    }
    hr = converter->lpVtbl->Initialize(converter, (IWICBitmapSource *)frame,
                                       &GUID_WICPixelFormat32bppRGBA,
                                       WICBitmapDitherTypeNone, NULL, 0.0,
                                       WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "WIC RGBA conversion failed for '%s' (hr=0x%08lX)", path,
                  (unsigned long)hr);
        goto fail;
    }
    {
        const UINT stride = width * 4u;
        const UINT bytes = stride * height;
        pixels = (unsigned char *)malloc(bytes);
        if (pixels == NULL) {
            wn_d3d11_set_error(gpu, "out of memory decoding image '%s'", path);
            goto fail;
        }
        hr = converter->lpVtbl->CopyPixels(converter, NULL, stride, bytes, pixels);
        if (FAILED(hr)) {
            wn_d3d11_set_error(gpu, "WIC CopyPixels failed for '%s' (hr=0x%08lX)", path,
                      (unsigned long)hr);
            goto fail;
        }
    }
    converter->lpVtbl->Release(converter);
    frame->lpVtbl->Release(frame);
    decoder->lpVtbl->Release(decoder);
    *pixels_out = pixels;
    *width_out = (int)width;
    *height_out = (int)height;
    return 0;

fail:
    free(pixels);
    if (converter != NULL) converter->lpVtbl->Release(converter);
    if (frame != NULL) frame->lpVtbl->Release(frame);
    if (decoder != NULL) decoder->lpVtbl->Release(decoder);
    return 1;
}

/*
 * Image cache budget. Decoded textures are cached by path; the cache is an LRU
 * bounded by decoded bytes so a media library cannot exhaust VRAM. Entries
 * referenced by the frame being uploaded are pinned and never evicted for that
 * frame; if one frame alone exceeds the budget the cache overflows by design
 * (correct pixels beat the accounting limit) and shrinks at the next upload.
 */
#define WN_IMAGE_CACHE_DEFAULT_MB 256

size_t wn_d3d11_image_cache_budget_bytes(void)
{
    const char *env = getenv("WN_IMAGE_CACHE_MB");
    long mb = WN_IMAGE_CACHE_DEFAULT_MB;

    if (env != NULL && env[0] != '\0') {
        char *end = NULL;
        long parsed = strtol(env, &end, 10);
        if (end != env && end != NULL && *end == '\0' && parsed >= 0 && parsed <= 16384) {
            mb = parsed;
        }
    }
    return (size_t)mb * 1024u * 1024u;
}

void wn_d3d11_release_image_entry(WnD3D11Image *entry)
{
    if (entry->view != NULL) {
        entry->view->lpVtbl->Release(entry->view);
    }
    if (entry->texture != NULL) {
        entry->texture->lpVtbl->Release(entry->texture);
    }
    wn_free_(entry->path);
    memset(entry, 0, sizeof(*entry));
}

static void remove_image_entry(WnD3D11 *gpu, int index)
{
    WnD3D11Image *entry = &gpu->images[index];

    gpu->image_cache_bytes -= entry->bytes;
    wn_d3d11_release_image_entry(entry);
    if (index + 1 < gpu->image_count) {
        memmove(&gpu->images[index], &gpu->images[index + 1],
                (size_t)(gpu->image_count - index - 1) * sizeof(WnD3D11Image));
    }
    --gpu->image_count;
}

/* Evicts least-recently-used entries not pinned by the current frame. */
static void evict_images_for(WnD3D11 *gpu, size_t incoming_bytes)
{
    while (gpu->image_cache_bytes + incoming_bytes > gpu->image_cache_budget) {
        int victim = -1;
        unsigned long long oldest = 0;
        int i;

        for (i = 0; i < gpu->image_count; ++i) {
            if (gpu->images[i].frame == gpu->image_frame) {
                continue;
            }
            if (victim < 0 || gpu->images[i].last_used < oldest) {
                victim = i;
                oldest = gpu->images[i].last_used;
            }
        }
        if (victim < 0) {
            break;
        }
        remove_image_entry(gpu, victim);
    }
}

/* Marks every cached image of the incoming frame as pinned and recently used. */
void wn_d3d11_touch_frame_images(WnD3D11 *gpu, const wn_display_list *list)
{
    int b;

    ++gpu->image_frame;
    if (list == NULL) {
        return;
    }
    for (b = 0; b < list->image_batch_count; ++b) {
        const wn_image_batch *batch = &list->image_batches[b];
        int i;
        if (batch->src == NULL) {
            continue;
        }
        for (i = 0; i < gpu->image_count; ++i) {
            if (strcmp(gpu->images[i].path, batch->src) == 0) {
                gpu->images[i].frame = gpu->image_frame;
                gpu->images[i].last_used = ++gpu->image_cache_tick;
                break;
            }
        }
    }
}

WnD3D11Image *wn_d3d11_find_cached_image(WnD3D11 *gpu, const char *path)
{
    int i;
    for (i = 0; i < gpu->image_count; ++i) {
        if (strcmp(gpu->images[i].path, path) == 0) {
            gpu->images[i].frame = gpu->image_frame;
            gpu->images[i].last_used = ++gpu->image_cache_tick;
            return &gpu->images[i];
        }
    }
    return NULL;
}

WnD3D11Image *wn_d3d11_ensure_image_texture(WnD3D11 *gpu, const char *path)
{
    WnD3D11Image *entry;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA initial;
    unsigned char *pixels = NULL;
    int width = 0;
    int height = 0;
    HRESULT hr;

    entry = wn_d3d11_find_cached_image(gpu, path);
    if (entry != NULL) {
        return entry;
    }
    if (decode_image_rgba(gpu, path, &pixels, &width, &height) != 0) {
        return NULL;
    }
    evict_images_for(gpu, (size_t)width * (size_t)height * 4u);
    if (gpu->image_count >= gpu->image_cache_capacity) {
        int capacity = gpu->image_cache_capacity > 0 ? gpu->image_cache_capacity * 2 : 8;
        WnD3D11Image *grown = (WnD3D11Image *)realloc(
            gpu->images, (size_t)capacity * sizeof(WnD3D11Image));
        if (grown == NULL) {
            free(pixels);
            wn_d3d11_set_error(gpu, "out of memory growing the image cache");
            return NULL;
        }
        gpu->images = grown;
        gpu->image_cache_capacity = capacity;
    }

    memset(&desc, 0, sizeof(desc));
    desc.Width = (UINT)width;
    desc.Height = (UINT)height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    memset(&initial, 0, sizeof(initial));
    initial.pSysMem = pixels;
    initial.SysMemPitch = (UINT)width * 4u;
    initial.SysMemSlicePitch = (UINT)width * 4u * (UINT)height;

    entry = &gpu->images[gpu->image_count];
    memset(entry, 0, sizeof(*entry));
    hr = gpu->device->lpVtbl->CreateTexture2D(gpu->device, &desc, &initial,
                                              &entry->texture);
    if (FAILED(hr) || entry->texture == NULL) {
        free(pixels);
        wn_d3d11_set_error(gpu, "image texture creation failed for '%s' (hr=0x%08lX)", path,
                  (unsigned long)hr);
        return NULL;
    }
    hr = gpu->device->lpVtbl->CreateShaderResourceView(
        gpu->device, (ID3D11Resource *)entry->texture, NULL, &entry->view);
    free(pixels);
    if (FAILED(hr) || entry->view == NULL) {
        entry->texture->lpVtbl->Release(entry->texture);
        wn_d3d11_set_error(gpu, "image SRV creation failed for '%s' (hr=0x%08lX)", path,
                  (unsigned long)hr);
        return NULL;
    }
    entry->path = wn_strdup_(path);
    if (entry->path == NULL) {
        entry->view->lpVtbl->Release(entry->view);
        entry->texture->lpVtbl->Release(entry->texture);
        wn_d3d11_set_error(gpu, "out of memory caching image '%s'", path);
        return NULL;
    }
    entry->width = width;
    entry->height = height;
    entry->bytes = (size_t)width * (size_t)height * 4u;
    entry->last_used = ++gpu->image_cache_tick;
    entry->frame = gpu->image_frame;
    gpu->image_cache_bytes += entry->bytes;
    ++gpu->image_count;
    return entry;
}
