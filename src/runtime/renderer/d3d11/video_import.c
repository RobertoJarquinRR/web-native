/*
 * video_import.c - D3D11VA import: video processor and decoder surfaces.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

static WnD3D11VideoTexture *video_free_import_slot(WnD3D11 *gpu)
{
    int i;
    for (i = 0; i < gpu->video_import_count; ++i) {
        if (gpu->video_import_entries[i].id == 0) {
            return &gpu->video_import_entries[i];
        }
    }
    if (gpu->video_import_count >= WN_D3D11_VIDEO_IMPORTS) {
        return NULL;
    }
    if (gpu->video_import_count == gpu->video_import_capacity) {
        int capacity = gpu->video_import_capacity > 0
                           ? gpu->video_import_capacity * 2
                           : 4;
        WnD3D11VideoTexture *grown = (WnD3D11VideoTexture *)realloc(
            gpu->video_import_entries, (size_t)capacity * sizeof(*grown));
        if (grown == NULL) {
            return NULL;
        }
        memset(grown + gpu->video_import_capacity, 0,
               (size_t)(capacity - gpu->video_import_capacity) *
                   sizeof(*grown));
        gpu->video_import_entries = grown;
        gpu->video_import_capacity = capacity;
    }
    return &gpu->video_import_entries[gpu->video_import_count++];
}
/* ------------------------------------------------- E5c D3D11VA import --- */

static int video_ensure_processor(WnD3D11 *gpu, int in_w, int in_h,
                                  DXGI_FORMAT in_format, int out_w, int out_h)
{
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC content;
    ID3D11VideoProcessorEnumerator *enumerator = NULL;
    ID3D11VideoProcessor *processor = NULL;
    UINT flags = 0;
    HRESULT hr;

    if (gpu->video_device == NULL || gpu->video_context == NULL) {
        return -1;
    }
    if (gpu->vp != NULL && gpu->vp_enum != NULL && gpu->vp_in_w == in_w &&
        gpu->vp_in_h == in_h && gpu->vp_out_w == out_w &&
        gpu->vp_out_h == out_h && gpu->vp_in_format == in_format) {
        return 0;
    }
    wn_d3d11_release((IUnknown *)gpu->vp);
    gpu->vp = NULL;
    wn_d3d11_release((IUnknown *)gpu->vp_enum);
    gpu->vp_enum = NULL;
    memset(&content, 0, sizeof(content));
    content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    content.InputFrameRate.Numerator = 60;
    content.InputFrameRate.Denominator = 1;
    content.InputWidth = (UINT)in_w;
    content.InputHeight = (UINT)in_h;
    content.OutputFrameRate.Numerator = 60;
    content.OutputFrameRate.Denominator = 1;
    content.OutputWidth = (UINT)out_w;
    content.OutputHeight = (UINT)out_h;
    content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    hr = gpu->video_device->lpVtbl->CreateVideoProcessorEnumerator(
        gpu->video_device, &content, &enumerator);
    if (FAILED(hr) || enumerator == NULL) {
        wn_d3d11_set_error(gpu, "CreateVideoProcessorEnumerator failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return -1;
    }
    if (FAILED(enumerator->lpVtbl->CheckVideoProcessorFormat(
            enumerator, in_format, &flags)) ||
        (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) == 0) {
        enumerator->lpVtbl->Release(enumerator);
        wn_d3d11_set_error(gpu, "video processor rejects input format %u",
                  (unsigned)in_format);
        return -1;
    }
    flags = 0;
    if (FAILED(enumerator->lpVtbl->CheckVideoProcessorFormat(
            enumerator, DXGI_FORMAT_B8G8R8A8_UNORM, &flags)) ||
        (flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) == 0) {
        enumerator->lpVtbl->Release(enumerator);
        wn_d3d11_set_error(gpu, "video processor rejects BGRA output");
        return -1;
    }
    hr = gpu->video_device->lpVtbl->CreateVideoProcessor(gpu->video_device,
                                                         enumerator, 0,
                                                         &processor);
    if (FAILED(hr) || processor == NULL) {
        enumerator->lpVtbl->Release(enumerator);
        wn_d3d11_set_error(gpu, "CreateVideoProcessor failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return -1;
    }
    gpu->vp_enum = enumerator;
    gpu->vp = processor;
    gpu->vp_in_w = in_w;
    gpu->vp_in_h = in_h;
    gpu->vp_out_w = out_w;
    gpu->vp_out_h = out_h;
    gpu->vp_in_format = in_format;
    return 0;
}

static void video_processor_color(const wn_video_frame *desc,
                                  D3D11_VIDEO_PROCESSOR_COLOR_SPACE *in,
                                  D3D11_VIDEO_PROCESSOR_COLOR_SPACE *out)
{
    uint32_t color = desc != NULL ? desc->color : 0;
    uint32_t matrix = color & 0xFFu;
    uint32_t range = (color >> 8) & 0xFFu;
    memset(in, 0, sizeof(*in));
    memset(out, 0, sizeof(*out));
    in->Usage = 0; /* playback */
    in->RGB_Range = 0;
    /* D3D11 exposes BT.601 and BT.709 here; BT.2020 is out of scope for v1. */
    in->YCbCr_Matrix = matrix == WN_MATRIX_BT601 ? 0 : 1;
    in->Nominal_Range = range == WN_RANGE_FULL
                            ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                            : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    out->Usage = 0;
    out->RGB_Range = 0;
    out->YCbCr_Matrix = 0;
    out->Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
}

static wn_media_status video_import_processor(WnD3D11 *gpu,
                                              ID3D11Texture2D *texture,
                                              const D3D11_TEXTURE2D_DESC *td,
                                              uint32_t slice,
                                              const wn_video_frame *desc,
                                              uint64_t *out_texture)
{
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_desc;
    ID3D11VideoProcessorInputView *input_view = NULL;
    D3D11_VIDEO_PROCESSOR_STREAM stream;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color_in;
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE color_out;
    WnD3D11VideoTexture *entry;
    RECT source_rect;
    RECT dest_rect;
    int rot = (int)(desc != NULL ? desc->rotation_deg : 0u);
    int vis_w;
    int vis_h;
    double t0;
    HRESULT hr;

    if (gpu->video_device == NULL || gpu->video_context == NULL) {
        return WN_MEDIA_GPU;
    }
    vis_w = desc != NULL && desc->display_width > 0 ? desc->display_width
                                                    : (int)td->Width;
    vis_h = desc != NULL && desc->display_height > 0 ? desc->display_height
                                                     : (int)td->Height;
    if (rot == 90 || rot == 270) {
        int tmp = vis_w;
        vis_w = vis_h;
        vis_h = tmp;
    }
    if (vis_w <= 0 || vis_h <= 0 || vis_w > 8192 || vis_h > 8192) {
        return WN_MEDIA_INTERNAL;
    }
    if (wn_d3d11_video_ring_ensure(gpu, vis_w, vis_h, WN_PIXEL_BGRA8, 1) != 0) {
        return WN_MEDIA_GPU;
    }
    if (video_ensure_processor(gpu, (int)td->Width, (int)td->Height,
                               td->Format, vis_w, vis_h) != 0) {
        return WN_MEDIA_GPU;
    }
    memset(&input_desc, 0, sizeof(input_desc));
    if (td->ArraySize > 1 && slice >= td->ArraySize) {
        return WN_MEDIA_GPU;
    }
    /* D3D11's VPIV has a single TEXTURE2D dimension; ArraySlice selects the
     * decoder DPB slice (0 for a plain 2D texture). */
    input_desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    input_desc.Texture2D.MipSlice = 0;
    input_desc.Texture2D.ArraySlice = td->ArraySize > 1 ? slice : 0;
    hr = gpu->video_device->lpVtbl->CreateVideoProcessorInputView(
        gpu->video_device, (ID3D11Resource *)texture, gpu->vp_enum,
        &input_desc, &input_view);
    if (FAILED(hr) || input_view == NULL) {
        wn_d3d11_set_error(gpu, "CreateVideoProcessorInputView failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return WN_MEDIA_GPU;
    }
    t0 = wn_now_ms();
    entry = wn_d3d11_video_free_slot(gpu);
    if (entry == NULL) {
        input_view->lpVtbl->Release(input_view);
        gpu->video_dropped += 1;
        return WN_MEDIA_GPU;
    }
    if (entry->output_view == NULL) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_desc;
        memset(&output_desc, 0, sizeof(output_desc));
        output_desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        output_desc.Texture2D.MipSlice = 0;
        hr = gpu->video_device->lpVtbl->CreateVideoProcessorOutputView(
            gpu->video_device, (ID3D11Resource *)entry->texture, gpu->vp_enum,
            &output_desc, &entry->output_view);
        if (FAILED(hr) || entry->output_view == NULL) {
            input_view->lpVtbl->Release(input_view);
            wn_d3d11_set_error(gpu,
                      "CreateVideoProcessorOutputView failed (hr=0x%08lX)",
                      (unsigned long)hr);
            return WN_MEDIA_GPU;
        }
    }
    video_processor_color(desc, &color_in, &color_out);
    source_rect.left = 0;
    source_rect.top = 0;
    source_rect.right = (LONG)vis_w;
    source_rect.bottom = (LONG)vis_h;
    dest_rect.left = 0;
    dest_rect.top = 0;
    dest_rect.right = (LONG)vis_w;
    dest_rect.bottom = (LONG)vis_h;
    gpu->video_context->lpVtbl->VideoProcessorSetStreamFrameFormat(
        gpu->video_context, gpu->vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    gpu->video_context->lpVtbl->VideoProcessorSetStreamSourceRect(
        gpu->video_context, gpu->vp, 0, TRUE, &source_rect);
    gpu->video_context->lpVtbl->VideoProcessorSetStreamDestRect(
        gpu->video_context, gpu->vp, 0, TRUE, &dest_rect);
    gpu->video_context->lpVtbl->VideoProcessorSetStreamColorSpace(
        gpu->video_context, gpu->vp, 0, &color_in);
    gpu->video_context->lpVtbl->VideoProcessorSetOutputColorSpace(
        gpu->video_context, gpu->vp, &color_out);
    memset(&stream, 0, sizeof(stream));
    stream.Enable = TRUE;
    stream.pInputSurface = input_view;
    hr = gpu->video_context->lpVtbl->VideoProcessorBlt(
        gpu->video_context, gpu->vp, entry->output_view, 0, 1, &stream);
    if (FAILED(hr)) {
        input_view->lpVtbl->Release(input_view);
        wn_d3d11_set_error(gpu, "VideoProcessorBlt failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return WN_MEDIA_GPU;
    }
    /* The queued blit still reads both objects: hold them until this slot is
     * reused (ring depth 4). */
    entry->import_texture = texture;
    texture->lpVtbl->AddRef(texture);
    entry->import_input = input_view;
    entry->pixel_format = WN_PIXEL_BGRA8;
    entry->color = desc != NULL ? desc->color : 0;
    entry->width = vis_w;
    entry->height = vis_h;
    entry->format = DXGI_FORMAT_B8G8R8A8_UNORM;
    entry->src_w = vis_w;
    entry->src_h = vis_h;
    entry->tex_w = vis_w;
    entry->tex_h = vis_h;
    entry->id = wn_d3d11_video_next_id(gpu);
    gpu->video_imports += 1;
    gpu->video_last_upload_ms = wn_now_ms() - t0;
    *out_texture = entry->id;
    return WN_MEDIA_OK;
}

static wn_media_status video_import_rgb(WnD3D11 *gpu, ID3D11Texture2D *texture,
                                        const D3D11_TEXTURE2D_DESC *td,
                                        uint32_t slice,
                                        const wn_video_frame *desc,
                                        uint64_t *out_texture)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc;
    ID3D11ShaderResourceView *view = NULL;
    WnD3D11VideoTexture *entry;
    int rot = (int)(desc != NULL ? desc->rotation_deg : 0u);
    int vis_w = desc != NULL && desc->display_width > 0 ? desc->display_width
                                                        : (int)td->Width;
    int vis_h = desc != NULL && desc->display_height > 0 ? desc->display_height
                                                         : (int)td->Height;
    HRESULT hr;

    if (rot == 90 || rot == 270) {
        int tmp = vis_w;
        vis_w = vis_h;
        vis_h = tmp;
    }
    memset(&srv_desc, 0, sizeof(srv_desc));
    srv_desc.Format = td->Format;
    if (td->ArraySize > 1) {
        if (slice >= td->ArraySize) {
            return WN_MEDIA_GPU;
        }
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        srv_desc.Texture2DArray.MostDetailedMip = 0;
        srv_desc.Texture2DArray.MipLevels = 1;
        srv_desc.Texture2DArray.FirstArraySlice = slice;
        srv_desc.Texture2DArray.ArraySize = 1;
    } else {
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MostDetailedMip = 0;
        srv_desc.Texture2D.MipLevels = 1;
    }
    hr = gpu->device->lpVtbl->CreateShaderResourceView(
        gpu->device, (ID3D11Resource *)texture, &srv_desc, &view);
    if (FAILED(hr) || view == NULL) {
        wn_d3d11_set_error(gpu, "import CreateShaderResourceView failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return WN_MEDIA_GPU;
    }
    entry = video_free_import_slot(gpu);
    if (entry == NULL) {
        view->lpVtbl->Release(view);
        gpu->video_dropped += 1;
        return WN_MEDIA_GPU;
    }
    entry->texture = texture;
    texture->lpVtbl->AddRef(texture);
    entry->view = view;
    entry->width = vis_w;
    entry->height = vis_h;
    entry->format = td->Format;
    entry->pixel_format = td->Format == DXGI_FORMAT_B8G8R8A8_UNORM
                              ? WN_PIXEL_BGRA8
                              : WN_PIXEL_RGBA8;
    entry->color = desc != NULL ? desc->color : 0;
    entry->src_w = vis_w;
    entry->src_h = vis_h;
    entry->tex_w = (int)td->Width;
    entry->tex_h = (int)td->Height;
    entry->id = wn_d3d11_video_next_id(gpu);
    gpu->video_imports += 1;
    *out_texture = entry->id;
    return WN_MEDIA_OK;
}

wn_media_status wn_d3d11_video_import_native(void *context,
                                                void *native_texture,
                                                uint32_t slice,
                                                const wn_video_frame *desc,
                                                uint64_t *out_texture)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    ID3D11Texture2D *texture = (ID3D11Texture2D *)native_texture;
    D3D11_TEXTURE2D_DESC td;

    if (gpu == NULL || texture == NULL || out_texture == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    *out_texture = 0;
    memset(&td, 0, sizeof(td));
    texture->lpVtbl->GetDesc(texture, &td);
    if (td.Format == DXGI_FORMAT_NV12 || td.Format == DXGI_FORMAT_P010) {
        return video_import_processor(gpu, texture, &td, slice, desc,
                                      out_texture);
    }
    if (td.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
        td.Format == DXGI_FORMAT_R8G8B8A8_UNORM) {
        return video_import_rgb(gpu, texture, &td, slice, desc, out_texture);
    }
    return WN_MEDIA_UNSUPPORTED_CODEC;
}
