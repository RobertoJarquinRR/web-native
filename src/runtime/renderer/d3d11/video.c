/*
 * video.c - video sink, texture ring, YUV upload and per-draw constants.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

/* --------------------------------------------------- video sink (E4/E5c) */
/*
 * Software upload path from docs/media-v1.md §3.3/§4.3, E5a1/E5c: a ring of
 * reusable textures. Creating a 1920x1080 texture per frame dominated
 * playback, so the sink allocates WN_D3D11_VIDEO_RING slots once per
 * (size, pixel format) and streams every frame into one. The opaque id is
 * unique per upload; release_texture() only returns the slot to the free
 * list.
 *
 * E5c adds the two-plane YUV path: NV12 uses R8 + R8G8, P010 uses R16 +
 * R16G16, and the YUV pixel shader applies the BT.601/709/2020 matrix and the
 * limited/full range from the frame metadata. RGBA8/BGRA8 still use one plane.
 * D3D11VA decoder surfaces are imported through a D3D11 video processor into
 * a BGRA ring slot: no CPU readback and no per-frame texture allocation.
 */

typedef struct {
    float row_r[4];
    float row_g[4];
    float row_b[4];
    float params[4];   /* y offset, chroma offset, sample scale, rotation */
    float uv_scale[4]; /* visible / texture size */
} WnVideoParams;

static void video_texture_release(WnD3D11VideoTexture *entry)
{
    if (entry == NULL) {
        return;
    }
    wn_d3d11_release((IUnknown *)entry->view);
    wn_d3d11_release((IUnknown *)entry->texture);
    wn_d3d11_release((IUnknown *)entry->view2);
    wn_d3d11_release((IUnknown *)entry->texture2);
    wn_d3d11_release((IUnknown *)entry->import_input);
    wn_d3d11_release((IUnknown *)entry->import_texture);
    wn_d3d11_release((IUnknown *)entry->output_view);
    memset(entry, 0, sizeof(*entry));
}

static void video_slot_clear_import(WnD3D11VideoTexture *entry)
{
    wn_d3d11_release((IUnknown *)entry->import_input);
    wn_d3d11_release((IUnknown *)entry->import_texture);
    entry->import_input = NULL;
    entry->import_texture = NULL;
}

void wn_d3d11_video_imports_destroy(WnD3D11 *gpu)
{
    int i;
    for (i = 0; i < gpu->video_import_count; ++i) {
        video_texture_release(&gpu->video_import_entries[i]);
    }
    wn_free_(gpu->video_import_entries);
    gpu->video_import_entries = NULL;
    gpu->video_import_count = 0;
    gpu->video_import_capacity = 0;
}

void wn_d3d11_video_textures_destroy(WnD3D11 *gpu)
{
    int i;
    for (i = 0; i < gpu->video_count; ++i) {
        video_texture_release(&gpu->videos[i]);
    }
    wn_free_(gpu->videos);
    gpu->videos = NULL;
    gpu->video_count = 0;
    gpu->video_capacity = 0;
    /* Output views and the processor reference the textures above. */
    wn_d3d11_release((IUnknown *)gpu->vp);
    gpu->vp = NULL;
    wn_d3d11_release((IUnknown *)gpu->vp_enum);
    gpu->vp_enum = NULL;
}

WnD3D11VideoTexture *wn_d3d11_video_texture_find(WnD3D11 *gpu, uint64_t id)
{
    int i;
    if (id == 0) {
        return NULL;
    }
    for (i = 0; i < gpu->video_count; ++i) {
        if (gpu->videos[i].id == id) {
            return &gpu->videos[i];
        }
    }
    for (i = 0; i < gpu->video_import_count; ++i) {
        if (gpu->video_import_entries[i].id == id) {
            return &gpu->video_import_entries[i];
        }
    }
    return NULL;
}

WnD3D11VideoTexture *wn_d3d11_video_free_slot(WnD3D11 *gpu)
{
    int i;
    for (i = 0; i < gpu->video_count; ++i) {
        if (gpu->videos[i].id == 0) {
            video_slot_clear_import(&gpu->videos[i]);
            return &gpu->videos[i];
        }
    }
    return NULL;
}


uint64_t wn_d3d11_video_next_id(WnD3D11 *gpu)
{
    uint64_t id = ++gpu->next_video_id;
    if (id == 0) {
        id = ++gpu->next_video_id;
    }
    return id;
}

static DXGI_FORMAT video_plane_format(uint32_t pixel_format, int plane,
                                      int render_target)
{
    switch (pixel_format) {
    case WN_PIXEL_RGBA8:
        return plane == 0 ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_UNKNOWN;
    case WN_PIXEL_BGRA8:
        /* Software BGRA keeps X8 (the driver copy is faster and MF's alpha is
         * undefined); the video-processor output uses BGRA8 because a video
         * output view cannot target X8. */
        return plane == 0 ? (render_target ? DXGI_FORMAT_B8G8R8A8_UNORM
                                           : DXGI_FORMAT_B8G8R8X8_UNORM)
                          : DXGI_FORMAT_UNKNOWN;
    case WN_PIXEL_NV12:
        if (plane == 0) {
            return DXGI_FORMAT_R8_UNORM;
        }
        return plane == 1 ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_UNKNOWN;
    case WN_PIXEL_P010:
        if (plane == 0) {
            return DXGI_FORMAT_R16_UNORM;
        }
        return plane == 1 ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_UNKNOWN;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

int wn_d3d11_video_is_yuv(uint32_t pixel_format)
{
    return pixel_format == WN_PIXEL_NV12 || pixel_format == WN_PIXEL_P010;
}

/* (Re)creates the ring for one size/pixel format. All slots are freed first so
 * a resolution or pixel-format change cannot leave a mismatched texture. */
int wn_d3d11_video_ring_ensure(WnD3D11 *gpu, int width, int height,
                             uint32_t pixel_format, int render_target)
{
    D3D11_TEXTURE2D_DESC desc;
    int i;
    int planes = wn_d3d11_video_is_yuv(pixel_format) ? 2 : 1;
    DXGI_FORMAT format0 = video_plane_format(pixel_format, 0, render_target);
    DXGI_FORMAT format1 = video_plane_format(pixel_format, 1, render_target);
    UINT bind0 = D3D11_BIND_SHADER_RESOURCE;

    if (format0 == DXGI_FORMAT_UNKNOWN ||
        (planes == 2 && format1 == DXGI_FORMAT_UNKNOWN)) {
        return -1;
    }
    if (gpu->video_count == WN_D3D11_VIDEO_RING && gpu->videos != NULL &&
        gpu->videos[0].width == width && gpu->videos[0].height == height &&
        gpu->videos[0].pixel_format == pixel_format &&
        gpu->videos[0].render_target == render_target &&
        gpu->videos[0].texture != NULL) {
        return 0;
    }
    wn_d3d11_video_textures_destroy(gpu);
    gpu->videos = (WnD3D11VideoTexture *)calloc(
        WN_D3D11_VIDEO_RING, sizeof(*gpu->videos));
    if (gpu->videos == NULL) {
        return -1;
    }
    gpu->video_capacity = WN_D3D11_VIDEO_RING;
    /* Set before creating so a mid-ring failure releases the slots built so far. */
    gpu->video_count = WN_D3D11_VIDEO_RING;
    if (render_target) {
        bind0 |= D3D11_BIND_RENDER_TARGET;
    }
    memset(&desc, 0, sizeof(desc));
    desc.Width = (UINT)width;
    desc.Height = (UINT)height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format0;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bind0;
    desc.CPUAccessFlags = 0;
    for (i = 0; i < WN_D3D11_VIDEO_RING; ++i) {
        WnD3D11VideoTexture *entry = &gpu->videos[i];
        HRESULT hr = gpu->device->lpVtbl->CreateTexture2D(gpu->device, &desc,
                                                          NULL,
                                                          &entry->texture);
        if (FAILED(hr) || entry->texture == NULL) {
            wn_d3d11_set_error(gpu, "video CreateTexture2D(%dx%d) failed (hr=0x%08lX)",
                      width, height, (unsigned long)hr);
            wn_d3d11_video_textures_destroy(gpu);
            return -1;
        }
        hr = gpu->device->lpVtbl->CreateShaderResourceView(
            gpu->device, (ID3D11Resource *)entry->texture, NULL, &entry->view);
        if (FAILED(hr) || entry->view == NULL) {
            wn_d3d11_set_error(gpu, "video CreateShaderResourceView failed (hr=0x%08lX)",
                      (unsigned long)hr);
            wn_d3d11_video_textures_destroy(gpu);
            return -1;
        }
        gpu->video_textures_created += 1;
        if (planes == 2) {
            memset(&desc, 0, sizeof(desc));
            desc.Width = (UINT)((width + 1) / 2);
            desc.Height = (UINT)((height + 1) / 2);
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = format1;
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            hr = gpu->device->lpVtbl->CreateTexture2D(
                gpu->device, &desc, NULL, &entry->texture2);
            if (FAILED(hr) || entry->texture2 == NULL) {
                wn_d3d11_set_error(gpu,
                          "video plane1 CreateTexture2D(%dx%d) failed "
                          "(hr=0x%08lX)",
                          (width + 1) / 2, (height + 1) / 2,
                          (unsigned long)hr);
                wn_d3d11_video_textures_destroy(gpu);
                return -1;
            }
            hr = gpu->device->lpVtbl->CreateShaderResourceView(
                gpu->device, (ID3D11Resource *)entry->texture2, NULL,
                &entry->view2);
            if (FAILED(hr) || entry->view2 == NULL) {
                wn_d3d11_set_error(gpu,
                          "video plane1 CreateShaderResourceView failed "
                          "(hr=0x%08lX)",
                          (unsigned long)hr);
                wn_d3d11_video_textures_destroy(gpu);
                return -1;
            }
            gpu->video_textures_created += 1;
            /* Restore plane 0 dimensions for the next slot. */
            desc.Width = (UINT)width;
            desc.Height = (UINT)height;
            desc.Format = format0;
            desc.BindFlags = bind0;
        }
        entry->width = width;
        entry->height = height;
        entry->format = format0;
        entry->pixel_format = pixel_format;
        entry->render_target = render_target;
        entry->src_w = width;
        entry->src_h = height;
        entry->tex_w = width;
        entry->tex_h = height;
    }
    gpu->video_count = WN_D3D11_VIDEO_RING;
    return 0;
}

static uint32_t video_sink_formats(void *context)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    uint32_t formats = WN_MEDIA_BIT(WN_PIXEL_RGBA8) |
                       WN_MEDIA_BIT(WN_PIXEL_BGRA8) |
                       WN_MEDIA_BIT(WN_PIXEL_NV12) |
                       WN_MEDIA_BIT(WN_PIXEL_P010);
    if (gpu != NULL && gpu->video_device != NULL &&
        gpu->video_context != NULL) {
        formats |= WN_MEDIA_BIT(WN_PIXEL_NATIVE);
    }
    return formats;
}

static uint32_t video_sink_native_kind(void *context)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (gpu != NULL && gpu->video_device != NULL &&
        gpu->video_context != NULL) {
        return WN_NATIVE_D3D11;
    }
    return WN_NATIVE_NONE;
}

static int video_sink_device(void *context, void **out_device)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (out_device != NULL) {
        *out_device = gpu != NULL && gpu->video_device != NULL
                          ? (void *)gpu->device
                          : NULL;
    }
    return out_device != NULL && *out_device != NULL;
}

static wn_media_status video_upload_planes(WnD3D11 *gpu,
                                           const wn_video_frame *frame,
                                           uint64_t *out_texture)
{
    const wn_media_plane *y;
    const wn_media_plane *uv;
    WnD3D11VideoTexture *entry;
    double t0;
    int is10 = frame->format == WN_PIXEL_P010;
    int min_uv_stride;

    if (frame->planes < 2) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    y = &frame->plane[0];
    uv = &frame->plane[1];
    if (y->data == NULL || uv->data == NULL || y->width <= 0 ||
        y->height <= 0 || y->width > 8192 || y->height > 8192) {
        return WN_MEDIA_INTERNAL;
    }
    min_uv_stride = ((y->width + 1) / 2) * (is10 ? 4 : 2);
    if (y->stride < y->width * (is10 ? 2 : 1) ||
        uv->stride < min_uv_stride) {
        return WN_MEDIA_INTERNAL;
    }
    if (wn_d3d11_video_ring_ensure(gpu, y->width, y->height, frame->format, 0) != 0) {
        gpu->video_dropped += 1;
        return WN_MEDIA_GPU;
    }
    t0 = wn_now_ms();
    entry = wn_d3d11_video_free_slot(gpu);
    if (entry == NULL) {
        gpu->video_dropped += 1;
        return WN_MEDIA_GPU;
    }
    gpu->context->lpVtbl->UpdateSubresource(
        gpu->context, (ID3D11Resource *)entry->texture, 0, NULL, y->data,
        (UINT)y->stride, 0);
    gpu->context->lpVtbl->UpdateSubresource(
        gpu->context, (ID3D11Resource *)entry->texture2, 0, NULL, uv->data,
        (UINT)uv->stride, 0);
    entry->pixel_format = frame->format;
    entry->color = frame->color;
    entry->src_w = y->width;
    entry->src_h = y->height;
    entry->tex_w = y->width;
    entry->tex_h = y->height;
    entry->id = wn_d3d11_video_next_id(gpu);
    gpu->video_uploads += 1;
    gpu->video_textures_reused += 1;
    gpu->video_last_upload_ms = wn_now_ms() - t0;
    *out_texture = entry->id;
    return WN_MEDIA_OK;
}

static wn_media_status video_upload_rgb(WnD3D11 *gpu,
                                        const wn_video_frame *frame,
                                        uint64_t *out_texture)
{
    const wn_media_plane *plane = &frame->plane[0];
    WnD3D11VideoTexture *entry;
    double t0;

    if (plane->data == NULL || plane->width <= 0 || plane->height <= 0 ||
        plane->stride <= 0 || plane->width > 8192 || plane->height > 8192) {
        return WN_MEDIA_INTERNAL;
    }
    if (wn_d3d11_video_ring_ensure(gpu, plane->width, plane->height, frame->format,
                          0) != 0) {
        gpu->video_dropped += 1;
        return WN_MEDIA_GPU;
    }
    t0 = wn_now_ms();
    entry = wn_d3d11_video_free_slot(gpu);
    if (entry == NULL) {
        gpu->video_dropped += 1;
        return WN_MEDIA_GPU;
    }
    gpu->context->lpVtbl->UpdateSubresource(
        gpu->context, (ID3D11Resource *)entry->texture, 0, NULL, plane->data,
        (UINT)plane->stride, 0);
    entry->pixel_format = frame->format;
    entry->color = frame->color;
    entry->src_w = plane->width;
    entry->src_h = plane->height;
    entry->tex_w = plane->width;
    entry->tex_h = plane->height;
    entry->id = wn_d3d11_video_next_id(gpu);
    gpu->video_uploads += 1;
    gpu->video_textures_reused += 1;
    gpu->video_last_upload_ms = wn_now_ms() - t0;
    *out_texture = entry->id;
    return WN_MEDIA_OK;
}

static wn_media_status video_sink_upload(void *context,
                                         const wn_video_frame *frame,
                                         uint64_t *out_texture)
{
    WnD3D11 *gpu = (WnD3D11 *)context;

    if (gpu == NULL || frame == NULL || out_texture == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    *out_texture = 0;
    if (wn_d3d11_video_is_yuv(frame->format)) {
        return video_upload_planes(gpu, frame, out_texture);
    }
    if (frame->format == WN_PIXEL_RGBA8 || frame->format == WN_PIXEL_BGRA8) {
        return video_upload_rgb(gpu, frame, out_texture);
    }
    return WN_MEDIA_UNSUPPORTED_CODEC;
}

static void video_sink_release_texture(void *context, uint64_t texture)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    int i;
    if (gpu == NULL || texture == 0) {
        return;
    }
    for (i = 0; i < gpu->video_count; ++i) {
        if (gpu->videos[i].id == texture) {
            /* Return the slot to the free list; the GPU objects stay alive and
             * any imported decoder surface is released on slot reuse. */
            gpu->videos[i].id = 0;
            return;
        }
    }
    for (i = 0; i < gpu->video_import_count; ++i) {
        if (gpu->video_import_entries[i].id == texture) {
            video_texture_release(&gpu->video_import_entries[i]);
            return;
        }
    }
}

static void video_sink_stats(void *context, wn_media_upload_stats *out)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    if (gpu == NULL) {
        return;
    }
    out->uploads = gpu->video_uploads;
    out->imports = gpu->video_imports;
    out->dropped = gpu->video_dropped;
    out->last_upload_ms = gpu->video_last_upload_ms;
    out->textures_created = gpu->video_textures_created;
    out->textures_reused = gpu->video_textures_reused;
    out->ring_slots = (uint32_t)gpu->video_capacity;
}

/* --------------------------------------------------- video color matrix */

static void video_color_row(uint32_t color, int bit10, float *rows,
                            float *y_off, float *c_off, float *sample_scale)
{
    uint32_t matrix = color & 0xFFu;
    uint32_t range = (color >> 8) & 0xFFu;
    int limited = range != WN_RANGE_FULL;
    double kr;
    double kb;
    double kg;
    double ys;
    double cs;
    double yo;
    double co;

    if (matrix == WN_MATRIX_BT601) {
        kr = 0.299;
        kb = 0.114;
    } else if (matrix == WN_MATRIX_BT2020_NCL) {
        kr = 0.2627;
        kb = 0.0593;
    } else {
        kr = 0.2126;
        kb = 0.0722;
    }
    kg = 1.0 - kr - kb;
    ys = limited ? (bit10 ? 1023.0 / 876.0 : 255.0 / 219.0) : 1.0;
    cs = limited ? (bit10 ? 1023.0 / 896.0 : 255.0 / 224.0) : 1.0;
    yo = limited ? (bit10 ? 64.0 / 1023.0 : 16.0 / 255.0) : 0.0;
    co = bit10 ? 512.0 / 1023.0 : 128.0 / 255.0;
    rows[0] = (float)ys;
    rows[1] = 0.0f;
    rows[2] = (float)(cs * 2.0 * (1.0 - kr));
    rows[3] = 0.0f;
    rows[4] = (float)ys;
    rows[5] = (float)(-cs * 2.0 * kb * (1.0 - kb) / kg);
    rows[6] = (float)(-cs * 2.0 * kr * (1.0 - kr) / kg);
    rows[7] = 0.0f;
    rows[8] = (float)ys;
    rows[9] = (float)(cs * 2.0 * (1.0 - kb));
    rows[10] = 0.0f;
    rows[11] = 0.0f;
    *y_off = (float)yo;
    *c_off = (float)co;
    *sample_scale = bit10 ? (float)(65535.0 / 65472.0) : 1.0f;
}

void wn_d3d11_video_params_update(WnD3D11 *gpu, uint32_t pixel_format,
                                uint32_t color, uint32_t rotation_deg,
                                int src_w, int src_h, int tex_w, int tex_h,
                                int is_yuv)
{
    D3D11_MAPPED_SUBRESOURCE mapped;
    WnVideoParams params;
    int rotation = rotation_deg == 90 ? 1 : rotation_deg == 180
                                                    ? 2
                                                    : rotation_deg == 270 ? 3 : 0;
    float y_off = 0.0f;
    float c_off = 0.0f;
    float sample_scale = 1.0f;
    float rows[12];

    memset(&params, 0, sizeof(params));
    if (is_yuv) {
        memset(rows, 0, sizeof(rows));
        video_color_row(color, pixel_format == WN_PIXEL_P010, rows, &y_off,
                        &c_off, &sample_scale);
        memcpy(params.row_r, rows, sizeof(params.row_r));
        memcpy(params.row_g, rows + 4, sizeof(params.row_g));
        memcpy(params.row_b, rows + 8, sizeof(params.row_b));
    }
    params.params[0] = y_off;
    params.params[1] = c_off;
    params.params[2] = sample_scale;
    params.params[3] = (float)rotation;
    params.uv_scale[0] = tex_w > 0 ? (float)src_w / (float)tex_w : 1.0f;
    params.uv_scale[1] = tex_h > 0 ? (float)src_h / (float)tex_h : 1.0f;
    if (gpu->video_params == NULL) {
        return;
    }
    if (FAILED(gpu->context->lpVtbl->Map(gpu->context,
                                         (ID3D11Resource *)gpu->video_params, 0,
                                         D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    memcpy(mapped.pData, &params, sizeof(params));
    gpu->context->lpVtbl->Unmap(gpu->context,
                                (ID3D11Resource *)gpu->video_params, 0);
}

static const wn_video_sink_ops g_d3d11_video_sink = {
    (uint32_t)sizeof(wn_video_sink_ops),
    WN_MEDIA_SINK_ABI,
    "d3d11-rgba",
    video_sink_formats,
    video_sink_native_kind,
    video_sink_device,
    video_sink_upload,
    wn_d3d11_video_import_native,
    video_sink_release_texture,
    video_sink_stats
};

const wn_video_sink_ops *wn_d3d11_video_sink(void *context)
{
    return context != NULL ? &g_d3d11_video_sink : NULL;
}
