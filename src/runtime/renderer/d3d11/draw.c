/*
 * draw.c - scissor state, range draws and layered replay.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

int wn_d3d11_set_scissor(WnD3D11 *gpu, float x, float y, float w, float h)
{
    int left = (int)floorf(x);
    int top = (int)floorf(y);
    int right = (int)ceilf(x + w);
    int bottom = (int)ceilf(y + h);
    D3D11_RECT rect;

    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > gpu->width) right = gpu->width;
    if (bottom > gpu->height) bottom = gpu->height;
    if (right <= left || bottom <= top) {
        return 0;
    }
    rect.left = (LONG)left;
    rect.top = (LONG)top;
    rect.right = (LONG)right;
    rect.bottom = (LONG)bottom;
    gpu->context->lpVtbl->RSSetScissorRects(gpu->context, 1, &rect);
    return 1;
}

/* Vertex class of one solid-stream vertex: 0 plain quad, 1 rounded shape,
 * 2 blob v10 gradient. */
static int solid_vertex_class(float mode)
{
    if (mode > 2.5f) {
        return 2;
    }
    return mode != 0.0f ? 1 : 0;
}

/* Upload one gradient descriptor into the per-quad constant buffer. The
 * layout mirrors kGradientShader: params, axis, 8 stop positions, 8 stop
 * colours, with one float4 row per array element. */
static void upload_gradient_params(WnD3D11 *gpu, const wn_gradient *gradient)
{
    D3D11_MAPPED_SUBRESOURCE mapped;
    float *data;
    int i;
    if (gpu->gradient_params == NULL) {
        return;
    }
    memset(&mapped, 0, sizeof(mapped));
    if (FAILED(gpu->context->lpVtbl->Map(gpu->context,
                                         (ID3D11Resource *)gpu->gradient_params,
                                         0, D3D11_MAP_WRITE_DISCARD, 0,
                                         &mapped))) {
        return;
    }
    data = (float *)mapped.pData;
    data[0] = (float)gradient->kind;
    data[1] = (float)gradient->stop_count;
    data[2] = gradient->repeating ? 1.0f : 0.0f;
    data[3] = 0.0f;
    memcpy(data + 4, gradient->axis, sizeof(gradient->axis));
    for (i = 0; i < WN_GRADIENT_MAX_STOPS; ++i) {
        data[8 + i * 4] = i < gradient->stop_count ? gradient->stop_pos[i]
                                                   : 0.0f;
    }
    memcpy(data + 40, gradient->stop_rgba, sizeof(gradient->stop_rgba));
    gpu->context->lpVtbl->Unmap(gpu->context,
                                (ID3D11Resource *)gpu->gradient_params, 0);
}

/* Plain quads, rounded shapes and gradients share the solid vertex buffer and
 * stride, so a span only needs an input layout + shader switch. Runs of equal
 * class collapse into one Draw; a page without rounded boxes issues exactly
 * the old call. A gradient quad needs its own constants, so its run draws six
 * vertices at a time with one small constant-buffer update each. */
void wn_d3d11_draw_solid_span(WnD3D11 *gpu, const wn_display_list *list,
                              const wn_vertex *vertices, int first, int count)
{
    int i = 0;
    if (vertices == NULL || first < 0 || count <= 0 ||
        gpu->uploaded_vertices <= 0) {
        return;
    }
    while (i < count) {
        int kind = solid_vertex_class(vertices[first + i].mode);
        int end = i + 1;
        while (end < count &&
               solid_vertex_class(vertices[first + end].mode) == kind) {
            ++end;
        }
        if (kind == 1) {
            gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->shape_layout);
            gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->shape_vs, NULL, 0);
            gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->shape_ps, NULL, 0);
            gpu->context->lpVtbl->Draw(gpu->context, (UINT)(end - i),
                                       (UINT)(first + i));
        } else if (kind == 2) {
            int q;
            gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->shape_layout);
            gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->shape_vs, NULL, 0);
            gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->gradient_ps, NULL, 0);
            gpu->context->lpVtbl->PSSetConstantBuffers(gpu->context, 0, 1,
                                                       &gpu->gradient_params);
            for (q = i; q + 5 < end; q += 6) {
                int index = (int)(vertices[first + q].half_width + 0.5f);
                if (list == NULL || index < 0 || index >= list->gradient_count) {
                    continue;
                }
                upload_gradient_params(gpu, &list->gradients[index]);
                gpu->context->lpVtbl->Draw(gpu->context, 6, (UINT)(first + q));
            }
        } else {
            gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->solid_layout);
            gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->solid_vs, NULL, 0);
            gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->solid_ps, NULL, 0);
            gpu->context->lpVtbl->Draw(gpu->context, (UINT)(end - i),
                                       (UINT)(first + i));
        }
        i = end;
    }
}

static void draw_solid_range(WnD3D11 *gpu, const wn_display_list *list,
                             const wn_paint_range *range)
{
    UINT stride;
    UINT offset = 0;
    if (range->count <= 0 || gpu->uploaded_vertices <= 0) {
        return;
    }
    if (!wn_d3d11_set_scissor(gpu, range->clip.x, range->clip.y, range->clip.w,
                     range->clip.h)) {
        return;
    }
    stride = (UINT)sizeof(wn_vertex);
    gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1,
                                             &gpu->solid_buffer, &stride, &offset);
    wn_d3d11_draw_solid_span(gpu, list, list->vertices, range->first,
                             range->count);
}

static void draw_image_range(WnD3D11 *gpu, const wn_paint_draw *draw)
{
    const wn_paint_range *range = &draw->image;
    WnD3D11Image *texture;
    UINT stride;
    UINT offset = 0;
    if (range->count <= 0 || draw->image_src == NULL ||
        gpu->uploaded_images <= 0) {
        return;
    }
    texture = wn_d3d11_find_cached_image(gpu, draw->image_src);
    if (texture == NULL || texture->view == NULL) {
        return;
    }
    if (!wn_d3d11_set_scissor(gpu, range->clip.x, range->clip.y, range->clip.w,
                     range->clip.h)) {
        return;
    }
    stride = (UINT)sizeof(wn_image_vertex);
    gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->image_layout);
    gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1,
                                             &gpu->image_buffer, &stride, &offset);
    gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->image_vs, NULL, 0);
    gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->image_ps, NULL, 0);
    gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
    gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1, &texture->view);
    gpu->context->lpVtbl->Draw(gpu->context, (UINT)range->count,
                               (UINT)range->first);
}

static void draw_glyph_range(WnD3D11 *gpu, const wn_paint_range *range)
{
    UINT stride;
    UINT offset = 0;
    if (range->count <= 0 || gpu->uploaded_glyphs <= 0 ||
        gpu->atlas_view == NULL) {
        return;
    }
    if (!wn_d3d11_set_scissor(gpu, range->clip.x, range->clip.y, range->clip.w,
                     range->clip.h)) {
        return;
    }
    stride = (UINT)sizeof(wn_glyph_vertex);
    gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->text_layout);
    gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1,
                                             &gpu->text_buffer, &stride, &offset);
    gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->text_vs, NULL, 0);
    gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->text_ps, NULL, 0);
    gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
    gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1,
                                               &gpu->atlas_view);
    gpu->context->lpVtbl->Draw(gpu->context, (UINT)range->count,
                               (UINT)range->first);
}

static void draw_video_range(WnD3D11 *gpu, const wn_paint_draw *draw)
{
    const wn_paint_range *range = &draw->video;
    WnD3D11VideoTexture *texture;
    UINT stride;
    UINT offset = 0;
    if (range->count <= 0 || draw->video_texture == 0 ||
        gpu->uploaded_images <= 0) {
        return;
    }
    texture = wn_d3d11_video_texture_find(gpu, draw->video_texture);
    if (texture == NULL || texture->view == NULL) {
        return;
    }
    if (!wn_d3d11_set_scissor(gpu, range->clip.x, range->clip.y, range->clip.w,
                     range->clip.h)) {
        return;
    }
    stride = (UINT)sizeof(wn_image_vertex);
    gpu->context->lpVtbl->IASetInputLayout(gpu->context, gpu->image_layout);
    gpu->context->lpVtbl->IASetVertexBuffers(gpu->context, 0, 1,
                                             &gpu->image_buffer, &stride, &offset);
    gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->image_vs, NULL, 0);
    gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->image_ps, NULL, 0);
    gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
    gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1,
                                               &texture->view);
    gpu->context->lpVtbl->Draw(gpu->context, (UINT)range->count,
                               (UINT)range->first);
}

/* One paint item in the layered replay, in the same pass order the flat
 * renderer uses: solids (background, shadow, input decorations, scrollbars),
 * then the video frame or image, then the native controls overlay, then text. */
void wn_d3d11_draw_paint_item(WnD3D11 *gpu, const wn_display_list *list,
                              const wn_paint_draw *draw)
{
    draw_solid_range(gpu, list, &draw->solid);
    draw_solid_range(gpu, list, &draw->decoration);
    draw_solid_range(gpu, list, &draw->input_body);
    draw_solid_range(gpu, list, &draw->scrollbar);
    draw_video_range(gpu, draw);
    draw_image_range(gpu, draw);
    draw_solid_range(gpu, list, &draw->control);
    draw_glyph_range(gpu, &draw->control_glyph);
    draw_glyph_range(gpu, &draw->glyph);
    draw_glyph_range(gpu, &draw->input_glyph);
}

static void composite_layer(WnD3D11 *gpu, ID3D11RenderTargetView *parent,
                            const WnD3D11LayerTarget *layer_target,
                            const wn_paint_layer *layer)
{
    D3D11_MAPPED_SUBRESOURCE mapped;
    ID3D11ShaderResourceView *views[1];
    ID3D11ShaderResourceView *null_views[1] = { NULL };

    gpu->context->lpVtbl->OMSetRenderTargets(gpu->context, 1, &parent, NULL);
    gpu->context->lpVtbl->IASetInputLayout(gpu->context, NULL);
    gpu->context->lpVtbl->VSSetShader(gpu->context, gpu->composite_vs, NULL, 0);
    gpu->context->lpVtbl->PSSetShader(gpu->context, gpu->composite_ps, NULL, 0);
    memset(&mapped, 0, sizeof(mapped));
    if (SUCCEEDED(gpu->context->lpVtbl->Map(gpu->context,
                                            (ID3D11Resource *)gpu->composite_params,
                                            0, D3D11_MAP_WRITE_DISCARD, 0,
                                            &mapped))) {
        ((float *)mapped.pData)[0] = layer->opacity;
        gpu->context->lpVtbl->Unmap(gpu->context,
                                    (ID3D11Resource *)gpu->composite_params, 0);
    }
    gpu->context->lpVtbl->PSSetConstantBuffers(gpu->context, 0, 1,
                                               &gpu->composite_params);
    gpu->context->lpVtbl->PSSetSamplers(gpu->context, 0, 1, &gpu->sampler);
    views[0] = layer_target->srv;
    gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1, views);
    gpu->context->lpVtbl->OMSetBlendState(gpu->context, gpu->composite_blend,
                                          NULL, 0xFFFFFFFFu);
    if (wn_d3d11_set_scissor(gpu, layer->clip.x, layer->clip.y, layer->clip.w,
                    layer->clip.h)) {
        gpu->context->lpVtbl->Draw(gpu->context, 3, 0);
    }
    gpu->context->lpVtbl->PSSetShaderResources(gpu->context, 0, 1, null_views);
    gpu->context->lpVtbl->OMSetBlendState(gpu->context, gpu->blend, NULL,
                                          0xFFFFFFFFu);
    gpu->context->lpVtbl->IASetPrimitiveTopology(gpu->context,
                                                 D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

int wn_d3d11_render_layered(WnD3D11 *gpu, const wn_display_list *list)
{
    ID3D11RenderTargetView *targets[WN_MAX_PAINT_LAYER_DEPTH];
    float transparent[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    int depth = 0;
    int i;

    if (list->layer_count > WN_MAX_PAINT_LAYERS) {
        wn_d3d11_set_error(gpu, "list has %d layers (max %d)", list->layer_count,
                  WN_MAX_PAINT_LAYERS);
        return 1;
    }
    targets[0] = gpu->rtv;
    for (i = 0; i < list->command_count; ++i) {
        const wn_paint_command *command = &list->commands[i];
        if (command->kind == WN_PAINT_CMD_DRAW) {
            if (command->item >= 0 && command->item < list->draw_count) {
                wn_d3d11_draw_paint_item(gpu, list,
                                        &list->draws[command->item]);
            }
            continue;
        }
        if (command->kind == WN_PAINT_CMD_BEGIN_LAYER) {
            WnD3D11LayerTarget *target;
            const wn_paint_layer *layer;
            if (command->layer < 0 || command->layer >= list->layer_count) {
                continue;
            }
            layer = &list->layers[command->layer];
            if (!layer->needs_texture) {
                /* z-index-only context: ordering was resolved when the item
                 * list was built, so its block replays inline here. */
                continue;
            }
            if (depth + 1 >= WN_MAX_PAINT_LAYER_DEPTH) {
                wn_d3d11_set_error(gpu, "layer nesting exceeds %d", WN_MAX_PAINT_LAYER_DEPTH);
                return 1;
            }
            if (wn_d3d11_ensure_layer_target(gpu, depth) != 0) {
                return 1;
            }
            target = &gpu->layer_targets[depth];
            gpu->context->lpVtbl->ClearRenderTargetView(gpu->context, target->rtv,
                                                        transparent);
            gpu->context->lpVtbl->OMSetRenderTargets(gpu->context, 1, &target->rtv,
                                                     NULL);
            targets[++depth] = target->rtv;
            continue;
        }
        if (command->kind == WN_PAINT_CMD_END_LAYER) {
            const wn_paint_layer *layer;
            if (depth <= 0 || command->layer < 0 ||
                command->layer >= list->layer_count) {
                continue;
            }
            layer = &list->layers[command->layer];
            if (!layer->needs_texture) {
                /* Matches the inline BEGIN above: nothing to composite. */
                continue;
            }
            composite_layer(gpu, targets[depth - 1], &gpu->layer_targets[depth - 1],
                            layer);
            --depth;
        }
    }
    return 0;
}
