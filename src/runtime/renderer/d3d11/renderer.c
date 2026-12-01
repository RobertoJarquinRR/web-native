/*
 * renderer.c - wn_renderer vtable, frame upload and teardown.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* Define the IIDs/CLSIDs used by the backend in this TU. */
#include <initguid.h>
#include "internal.h"

void wn_d3d11_set_error(WnD3D11 *gpu, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(gpu->error, sizeof(gpu->error), fmt, args);
    va_end(args);
    gpu->error[sizeof(gpu->error) - 1] = '\0';
}

void wn_d3d11_release(IUnknown *object)
{
    if (object != NULL) {
        object->lpVtbl->Release(object);
    }
}
int wn_d3d11_upload(void *context, const wn_display_list *list)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    size_t bytes;

    if (gpu == NULL || list == NULL) {
        return 1;
    }
    gpu->uploaded_vertices = 0;
    gpu->uploaded_glyphs = 0;
    gpu->uploaded_images = 0;
    wn_d3d11_touch_frame_images(gpu, list);

    if (list->atlas.pixels != NULL) {
        if (wn_d3d11_upload_atlas(gpu, &list->atlas) != 0) {
            return 1;
        }
    }

    if (list->vertex_count > 0) {
        bytes = (size_t)list->vertex_count * sizeof(wn_vertex);
        if (wn_d3d11_ensure_buffer(gpu, &gpu->solid_buffer, &gpu->solid_capacity, bytes) != 0 ||
            wn_d3d11_upload_vertices(gpu, gpu->solid_buffer, list->vertices, bytes) != 0) {
            return 1;
        }
        gpu->uploaded_vertices = list->vertex_count;
    }

    if (list->glyph_vertex_count > 0) {
        bytes = (size_t)list->glyph_vertex_count * sizeof(wn_glyph_vertex);
        if (wn_d3d11_ensure_buffer(gpu, &gpu->text_buffer, &gpu->text_capacity, bytes) != 0 ||
            wn_d3d11_upload_vertices(gpu, gpu->text_buffer, list->glyph_vertices, bytes) != 0) {
            return 1;
        }
        gpu->uploaded_glyphs = list->glyph_vertex_count;
    }

    if (list->image_vertex_count > 0) {
        int b;
        bytes = (size_t)list->image_vertex_count * sizeof(wn_image_vertex);
        if (wn_d3d11_ensure_buffer(gpu, &gpu->image_buffer, &gpu->image_capacity, bytes) != 0 ||
            wn_d3d11_upload_vertices(gpu, gpu->image_buffer, list->image_vertices, bytes) != 0) {
            return 1;
        }
        gpu->uploaded_images = list->image_vertex_count;
        for (b = 0; b < list->image_batch_count; ++b) {
            const wn_image_batch *batch = &list->image_batches[b];
            if (batch->src == NULL) {
                continue;
            }
            if (wn_d3d11_ensure_image_texture(gpu, batch->src) == NULL) {
                /* A broken poster only drops that quad; the frame stays alive. */
                gpu->stats.image_failures += 1;
                wn_d3d11_set_error(gpu, "image '%s' skipped (decode/cache failure #%d)",
                          batch->src, gpu->stats.image_failures);
                continue;
            }
        }
    }
    return 0;
}

void wn_d3d11_destroy(void *context)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    int i;
    if (gpu == NULL) {
        return;
    }
    if (gpu->context != NULL) {
        gpu->context->lpVtbl->ClearState(gpu->context);
        gpu->context->lpVtbl->Flush(gpu->context);
    }
    wn_d3d11_release((IUnknown *)gpu->solid_buffer);
    wn_d3d11_release((IUnknown *)gpu->text_buffer);
    wn_d3d11_release((IUnknown *)gpu->image_buffer);
    wn_d3d11_release_layer_targets(gpu);
    wn_d3d11_release((IUnknown *)gpu->composite_params);
    wn_d3d11_release((IUnknown *)gpu->composite_blend);
    wn_d3d11_release((IUnknown *)gpu->composite_ps);
    wn_d3d11_release((IUnknown *)gpu->composite_vs);
    for (i = 0; i < gpu->image_count; ++i) {
        wn_d3d11_release_image_entry(&gpu->images[i]);
    }
    wn_free_(gpu->images);
    wn_d3d11_video_textures_destroy(gpu);
    wn_d3d11_video_imports_destroy(gpu);
    wn_d3d11_release((IUnknown *)gpu->gradient_params);
    wn_d3d11_release((IUnknown *)gpu->gradient_ps);
    wn_d3d11_release((IUnknown *)gpu->video_params);
    wn_d3d11_release((IUnknown *)gpu->video_layout);
    wn_d3d11_release((IUnknown *)gpu->video_yuv_ps);
    wn_d3d11_release((IUnknown *)gpu->video_rgba_ps);
    wn_d3d11_release((IUnknown *)gpu->video_vs);
    wn_d3d11_release((IUnknown *)gpu->vp);
    wn_d3d11_release((IUnknown *)gpu->vp_enum);
    wn_d3d11_release((IUnknown *)gpu->video_context);
    wn_d3d11_release((IUnknown *)gpu->video_device);
    wn_d3d11_release((IUnknown *)gpu->wic);
    wn_d3d11_release((IUnknown *)gpu->raster);
    wn_d3d11_release((IUnknown *)gpu->blend);
    wn_d3d11_release((IUnknown *)gpu->sampler);
    wn_d3d11_release((IUnknown *)gpu->atlas_view);
    wn_d3d11_release((IUnknown *)gpu->atlas_texture);
    wn_d3d11_release((IUnknown *)gpu->image_layout);
    wn_d3d11_release((IUnknown *)gpu->image_ps);
    wn_d3d11_release((IUnknown *)gpu->image_vs);
    wn_d3d11_release((IUnknown *)gpu->text_layout);
    wn_d3d11_release((IUnknown *)gpu->text_ps);
    wn_d3d11_release((IUnknown *)gpu->text_vs);
    wn_d3d11_release((IUnknown *)gpu->shape_layout);
    wn_d3d11_release((IUnknown *)gpu->shape_ps);
    wn_d3d11_release((IUnknown *)gpu->shape_vs);
    wn_d3d11_release((IUnknown *)gpu->solid_layout);
    wn_d3d11_release((IUnknown *)gpu->solid_ps);
    wn_d3d11_release((IUnknown *)gpu->solid_vs);
    wn_d3d11_release((IUnknown *)gpu->rtv);
    wn_d3d11_release((IUnknown *)gpu->backbuffer);
    wn_d3d11_release((IUnknown *)gpu->swapchain);
    wn_d3d11_release((IUnknown *)gpu->context);
    wn_d3d11_release((IUnknown *)gpu->device);
    if (gpu->com_initialized) {
        CoUninitialize();
    }
    free(gpu);
}

const char *wn_d3d11_last_error(void *context)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (gpu == NULL || gpu->error[0] == '\0') {
        return NULL;
    }
    return gpu->error;
}

void wn_d3d11_get_info(void *context, wn_renderer_info *info)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (gpu != NULL && info != NULL) {
        *info = gpu->info;
    }
}

void wn_d3d11_get_stats(void *context, wn_renderer_stats *stats)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (gpu != NULL && stats != NULL) {
        *stats = gpu->stats;
    }
}

int wn_d3d11_readback(void *context, const char *path)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    if (gpu == NULL || path == NULL || path[0] == '\0') {
        return 1;
    }
    if (!gpu->offscreen) {
        wn_d3d11_set_error(gpu, "readback requires an offscreen surface");
        return 1;
    }
    if (wn_d3d11_capture_backbuffer(gpu, path) != 0) {
        wn_d3d11_set_error(gpu, "readback failed");
        return 1;
    }
    return 0;
}

int wn_d3d11_image_cache_count(void *context)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    return gpu != NULL ? gpu->image_count : -1;
}

long long wn_d3d11_image_cache_bytes(void *context)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    return gpu != NULL ? (long long)gpu->image_cache_bytes : -1;
}

static const wn_renderer_ops g_d3d11_ops = {
    "d3d11",
    wn_d3d11_init,
    wn_d3d11_resize,
    wn_d3d11_upload,
    wn_d3d11_render,
    wn_d3d11_destroy,
    wn_d3d11_last_error,
    wn_d3d11_get_info,
    wn_d3d11_get_stats,
    wn_d3d11_readback,
    wn_d3d11_image_cache_count,
    wn_d3d11_image_cache_bytes,
    wn_d3d11_video_sink
};

const wn_renderer_ops *wn_renderer_d3d11(void)
{
    return &g_d3d11_ops;
}
