/*
 * render.c - one frame: clear, flat passes and present.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

int wn_d3d11_render(void *context, const wn_display_list *list)
{
    WnD3D11 *gpu = (WnD3D11 *)context;
    float clear[4] = { 0.043137f, 0.054902f, 0.078431f, 1.0f };
    D3D11_VIEWPORT viewport;
    D3D11_RECT full_scissor;
    UINT stride;
    UINT offset = 0;
    double t0;
    double cpu_ms;
    double present_ms = 0.0;
    HRESULT hr;

    if (gpu == NULL) {
        return 1;
    }
    if (gpu->width <= 0 || gpu->height <= 0) {
        return 0;
    }
    if (gpu->device == NULL || gpu->context == NULL ||
        (gpu->swapchain == NULL && !gpu->offscreen)) {
        wn_d3d11_set_error(gpu, "renderer is not initialized");
        return 1;
    }
    if (gpu->rtv == NULL && wn_d3d11_create_render_target(gpu) != 0) {
        return 1;
    }
    if (list != NULL) {
        clear[0] = list->clear_color[0];
        clear[1] = list->clear_color[1];
        clear[2] = list->clear_color[2];
        clear[3] = list->clear_color[3];
    }

    t0 = wn_now_ms();
    gpu->context->lpVtbl->OMSetRenderTargets(gpu->context, 1, &gpu->rtv, NULL);
    gpu->context->lpVtbl->ClearRenderTargetView(gpu->context, gpu->rtv, clear);

    memset(&viewport, 0, sizeof(viewport));
    viewport.TopLeftX = 0.0f;
    viewport.TopLeftY = 0.0f;
    viewport.Width = (float)gpu->width;
    viewport.Height = (float)gpu->height;
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    gpu->context->lpVtbl->RSSetViewports(gpu->context, 1, &viewport);
    full_scissor.left = 0;
    full_scissor.top = 0;
    full_scissor.right = (LONG)gpu->width;
    full_scissor.bottom = (LONG)gpu->height;
    gpu->context->lpVtbl->RSSetScissorRects(gpu->context, 1, &full_scissor);
    gpu->context->lpVtbl->RSSetState(gpu->context, gpu->raster);
    gpu->context->lpVtbl->OMSetBlendState(gpu->context, gpu->blend, NULL, 0xFFFFFFFFu);
    gpu->context->lpVtbl->IASetPrimitiveTopology(gpu->context,
                                                 D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    if (list != NULL && list->layer_count > 1 && list->command_count > 0) {
        if (wn_d3d11_render_layered(gpu, list) != 0) {
            return 1;
        }
    } else {
    if (gpu->uploaded_vertices > 0 && list != NULL) {
        int b;
        stride = (UINT)sizeof(wn_vertex);
        gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1, &gpu->solid_buffer,
                                                 &stride, &offset);
        if (list->solid_batch_count > 0) {
            for (b = 0; b < list->solid_batch_count; ++b) {
                const wn_draw_batch *batch = &list->solid_batches[b];
                if (wn_d3d11_set_scissor(gpu, batch->clip_x, batch->clip_y, batch->clip_w,
                                batch->clip_h)) {
                    wn_d3d11_draw_solid_span(gpu, list, list->vertices,
                                             batch->first, batch->count);
                }
            }
        } else {
            wn_d3d11_draw_solid_span(gpu, list, list->vertices, 0,
                                     gpu->uploaded_vertices);
        }
    }

    if (gpu->uploaded_images > 0 && list != NULL && list->image_batch_count > 0) {
        int b;
        stride = (UINT)sizeof(wn_image_vertex);
        gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->image_layout);
        gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1, &gpu->image_buffer,
                                                 &stride, &offset);
        gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->image_vs, NULL, 0);
        gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->image_ps, NULL, 0);
        gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
        for (b = 0; b < list->image_batch_count; ++b) {
            const wn_image_batch *batch = &list->image_batches[b];
            WnD3D11Image *texture = batch->src != NULL
                                        ? wn_d3d11_find_cached_image(gpu, batch->src)
                                        : NULL;
            if (texture == NULL || texture->view == NULL) {
                continue;
            }
            if (!wn_d3d11_set_scissor(gpu, batch->clip_x, batch->clip_y, batch->clip_w,
                             batch->clip_h)) {
                continue;
            }
            gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1,
                                                       &texture->view);
            gpu->context->lpVtbl->Draw(gpu->context, (UINT)batch->count,
                                       (UINT)batch->first);
        }
    }

    if (gpu->uploaded_images > 0 && list != NULL &&
        list->video_batch_count > 0) {
        int b;
        stride = (UINT)sizeof(wn_image_vertex);
        gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->video_layout);
        gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1,
                                                 &gpu->image_buffer, &stride,
                                                 &offset);
        gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->video_vs, NULL, 0);
        gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
        gpu->context->lpVtbl->PSSetConstantBuffers(gpu->context, 0, 1,
                                                   &gpu->video_params);
        for (b = 0; b < list->video_batch_count; ++b) {
            const wn_video_batch *batch = &list->video_batches[b];
            WnD3D11VideoTexture *texture =
                wn_d3d11_video_texture_find(gpu, batch->texture);
            uint32_t pixel_format;
            int yuv;
            if (texture == NULL || texture->view == NULL) {
                continue;
            }
            pixel_format = texture->pixel_format != 0 ? texture->pixel_format
                                                      : batch->format;
            yuv = wn_d3d11_video_is_yuv(pixel_format);
            if (yuv && texture->view2 == NULL) {
                continue;
            }
            if (!wn_d3d11_set_scissor(gpu, batch->clip_x, batch->clip_y, batch->clip_w,
                             batch->clip_h)) {
                continue;
            }
            wn_d3d11_video_params_update(gpu, pixel_format,
                                texture->color != 0 ? texture->color
                                                    : batch->color,
                                batch->rotation_deg, texture->src_w,
                                texture->src_h, texture->tex_w,
                                texture->tex_h, yuv);
            if (yuv) {
                ID3D11ShaderResourceView *views[2];
                views[0] = texture->view;
                views[1] = texture->view2;
                gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 2,
                                                           views);
                gpu->context->lpVtbl->PSSetShader(gpu->context,
                                                  gpu->video_yuv_ps, NULL, 0);
            } else {
                gpu->context->lpVtbl->PSSetShaderResources(
                    gpu->context, 0, 1, &texture->view);
                gpu->context->lpVtbl->PSSetShader(gpu->context,
                                                  gpu->video_rgba_ps, NULL, 0);
            }
            gpu->context->lpVtbl->Draw(gpu->context, (UINT)batch->count,
                                       (UINT)batch->first);
        }
        /* The YUV pixel shader reads t1; unbind both so the glyph atlas and
         * later passes cannot inherit a stale plane view. */
        {
            ID3D11ShaderResourceView *none[2] = { NULL, NULL };
            gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 2,
                                                       none);
        }
    }

    /* E8: native <video controls> overlay. Solid quads that must land after
     * the frame, so they are a separate batch list replayed here. */
    if (gpu->uploaded_vertices > 0 && list != NULL &&
        list->overlay_batch_count > 0) {
        int b;
        stride = (UINT)sizeof(wn_vertex);
        gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1,
                                                 &gpu->solid_buffer, &stride,
                                                 &offset);
        for (b = 0; b < list->overlay_batch_count; ++b) {
            const wn_draw_batch *batch = &list->overlay_batches[b];
            if (wn_d3d11_set_scissor(gpu, batch->clip_x, batch->clip_y, batch->clip_w,
                            batch->clip_h)) {
                wn_d3d11_draw_solid_span(gpu, list, list->vertices,
                                         batch->first, batch->count);
            }
        }
    }

    if (gpu->uploaded_glyphs > 0 && gpu->atlas_view != NULL) {
        int b;
        stride = (UINT)sizeof(wn_glyph_vertex);
        gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->text_layout);
        gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1, &gpu->text_buffer,
                                                 &stride, &offset);
        gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->text_vs, NULL, 0);
        gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->text_ps, NULL, 0);
        gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
        gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1, &gpu->atlas_view);
        if (list != NULL && list->glyph_batch_count > 0) {
            for (b = 0; b < list->glyph_batch_count; ++b) {
                const wn_draw_batch *batch = &list->glyph_batches[b];
                if (wn_d3d11_set_scissor(gpu, batch->clip_x, batch->clip_y, batch->clip_w,
                                batch->clip_h)) {
                    gpu->context->lpVtbl->Draw(gpu->context, (UINT)batch->count,
                                               (UINT)batch->first);
                }
            }
        } else {
            gpu->context->lpVtbl->Draw(gpu->context, (UINT)gpu->uploaded_glyphs, 0);
        }
    }
    }
    cpu_ms = wn_now_ms() - t0;

    if (gpu->capture_path[0] != '\0' &&
        gpu->stats.frames + 1 == gpu->capture_frame) {
        if (wn_d3d11_capture_backbuffer(gpu, gpu->capture_path) != 0) {
            fprintf(stderr, "renderer: capture to '%s' failed\n", gpu->capture_path);
            fflush(stderr);
        } else {
            printf("renderer: captured frame %d -> %s\n", gpu->stats.frames + 1,
                   gpu->capture_path);
            fflush(stdout);
        }
    }

    if (gpu->offscreen) {
        /* No present: the frame stays in the render target until readback. */
        gpu->stats.frames += 1;
        gpu->stats.last_cpu_ms = cpu_ms;
        gpu->stats.last_present_ms = 0.0;
        return 0;
    }

    {
        double p0 = wn_now_ms();
        /* Present(1, 0) caps the app to the display refresh with vsync. */
        hr = gpu->swapchain->lpVtbl->Present(gpu->swapchain, 1, 0);
        present_ms = wn_now_ms() - p0;
    }
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "Present failed (hr=0x%08lX)", (unsigned long)hr);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            wn_d3d11_set_error(gpu, "D3D11 device removed/reset (hr=0x%08lX)",
                      (unsigned long)hr);
        }
        return 1;
    }

    {
        /* Real refresh from the swapchain, not from the Present block time:
         * PresentCount/SyncQPCTime stay honest even when the loop skips a
         * vblank or the compositor returns early. */
        DXGI_FRAME_STATISTICS frame_stats;
        if (SUCCEEDED(gpu->swapchain->lpVtbl->GetFrameStatistics(
                gpu->swapchain, &frame_stats))) {
            if (gpu->display_period_ms <= 0.0 && gpu->last_sync_qpc > 0 &&
                frame_stats.PresentCount > gpu->last_present_count) {
                uint64_t ticks = (uint64_t)frame_stats.SyncQPCTime.QuadPart -
                                 gpu->last_sync_qpc;
                uint32_t frames = frame_stats.PresentCount -
                                  gpu->last_present_count;
                LARGE_INTEGER freq;
                QueryPerformanceFrequency(&freq);
                if (ticks > 0 && frames > 0 && freq.QuadPart > 0) {
                    double period_ms = (double)ticks * 1000.0 /
                                       (double)freq.QuadPart / (double)frames;
                    if (period_ms >= 4.0 && period_ms <= 100.0) {
                        gpu->display_period_ms =
                            gpu->display_period_ms > 0.0
                                ? gpu->display_period_ms * 0.9 + period_ms * 0.1
                                : period_ms;
                    }
                }
            }
            gpu->last_present_count = frame_stats.PresentCount;
            gpu->last_sync_qpc = (uint64_t)frame_stats.SyncQPCTime.QuadPart;
        }
    }
    gpu->stats.frames += 1;
    gpu->stats.last_cpu_ms = cpu_ms;
    gpu->stats.last_present_ms = present_ms;
    gpu->stats.display_period_ms = gpu->display_period_ms;
    return 0;
}
