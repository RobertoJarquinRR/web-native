/*
 * render.c - frame build, present, resize and readback for the embedded view.
 *
 * wn_view_render advances media, relayouts, rebuilds the display list when
 * dirty, uploads and presents; the offscreen surface can copy the last frame
 * to PNG. Stats, backend/device strings and display-list counts come from the
 * same backend vtable.
 */

#include <string.h>

#include "core/wn_core_internal.h"
#include "view_internal.h"


void view_resize_internal(wn_view *view, int width, int height, float dpi)
{
    if (width < 0) width = 0;
    if (height < 0) height = 0;
    view->width = width;
    view->height = height;
    if (dpi > 0.0f) {
        view->dpi_scale = dpi;
    }
    wn_core_resize(view->core, width, height);
    if (view->ops != NULL && view->renderer != NULL) {
        view->ops->resize(view->renderer, width, height);
    }
    view_mark_geometry(view);
}

static void set_renderer_error(wn_view *view, const char *fallback)
{
    const char *message = NULL;
    if (view->ops != NULL && view->renderer != NULL && view->ops->last_error != NULL) {
        message = view->ops->last_error(view->renderer);
    }
    wn_set_error("%s", message != NULL ? message : fallback);
}

void wn_view_display_counts(const wn_view *view, int *vertices, int *glyphs, int *images)
{
    const wn_display_list *list;
    if (vertices != NULL) *vertices = 0;
    if (glyphs != NULL) *glyphs = 0;
    if (images != NULL) *images = 0;
    if (view == NULL || view->core == NULL) {
        return;
    }
    list = wn_core_display_list(view->core);
    if (list == NULL) {
        return;
    }
    if (vertices != NULL) *vertices = list->vertex_count;
    if (glyphs != NULL) *glyphs = list->glyph_vertex_count;
    if (images != NULL) *images = list->image_vertex_count;
}

int wn_view_image_cache_count(const wn_view *view)
{
    if (view == NULL || view->ops == NULL || view->renderer == NULL ||
        view->ops->image_cache_count == NULL) {
        return -1;
    }
    return view->ops->image_cache_count(view->renderer);
}

long long wn_view_image_cache_bytes(const wn_view *view)
{
    if (view == NULL || view->ops == NULL || view->renderer == NULL ||
        view->ops->image_cache_bytes == NULL) {
        return -1;
    }
    return view->ops->image_cache_bytes(view->renderer);
}

wn_status wn_view_readback(wn_view *view, const char *png_path)
{
    const wn_renderer_ops *ops;
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_readback: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (png_path == NULL || png_path[0] == '\0') {
        wn_set_error("wn_view_readback: path is empty");
        return WN_ERR_INVALID_ARGUMENT;
    }
    ops = view->ops;
    if (ops == NULL || ops->readback == NULL) {
        wn_set_error("wn_view_readback: backend has no readback");
        return WN_ERR_UNSUPPORTED;
    }
    if (ops->readback(view->renderer, png_path) != 0) {
        const char *error = ops->last_error != NULL
                                ? ops->last_error(view->renderer)
                                : NULL;
        wn_set_error("wn_view_readback: %s", error != NULL ? error : "backend error");
        return WN_ERR_GPU;
    }
    return WN_OK;
}

wn_status wn_view_resize(wn_view *view, int32_t width, int32_t height, float dpi_scale)
{
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_resize: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (width < 0 || height < 0 || width > 16384 || height > 16384) {
        wn_set_error("wn_view_resize: invalid size %dx%d", (int)width, (int)height);
        return WN_ERR_INVALID_ARGUMENT;
    }
    view_resize_internal(view, width, height, dpi_scale);
    return WN_OK;
}

wn_status wn_view_render(wn_view *view)
{
    const wn_display_list *list;
    wn_renderer_stats renderer_stats;
    double t0;
    double t1;
    double t_upload;
    double cpu_ms = 0.0;

    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_render: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (!view->loaded) {
        wn_set_error("wn_view_render: document not loaded (call wn_view_load first)");
        return WN_ERR_STATE;
    }
    if (view->width <= 0 || view->height <= 0) {
        return WN_OK;
    }

    t0 = wn_now_ms();
    /* E4 inline media loop: advance the state machine, then upload at most one
     * frame per node through the renderer sink before the list is built. */
    wn_core_media_tick(view->core);
    (void)wn_core_media_present(view->core);
    /* E7b: resolve the active cue set at the clock the presenter just used and
     * hand the composed block to paint before the list is rebuilt. A change
     * marks the view dirty, so a cue boundary redraws even between frames. */
    view_subtitles_refresh(view);
    if (wn_core_dirty(view->core)) {
        /* Host mutations mark the core dirty; make sure the display list is
         * rebuilt even when the setter did not touch view->geometry_dirty. */
        view->geometry_dirty = 1;
    }
    if (wn_core_needs_layout(view->core)) {
        wn_core_relayout(view->core);
        view->geometry_dirty = 1;
    }
    if (wn_core_input_focused(view->core) >= 0) {
        /* The caret blink phase is time based and lives outside the cached
         * display list, so a focused input rebuilds it on every frame. Resize,
         * scroll and reflow also move the caret without a blink reset, so sync
         * the platform IME boxes here before the list is rebuilt. */
        wn_core_ime_sync(view->core);
        view->geometry_dirty = 1;
    }
    if (view->geometry_dirty) {
        wn_core_build_display_list(view->core);
        view->geometry_dirty = 0;
        view->upload_dirty = 1;
    } else if (wn_core_media_dirty(view->core)) {
        /* A playing video asked for its current frame. The quad already in the
         * list is the same, so retarget the batch by texture id; the builder
         * and the upload only run when something else changed. */
        if (!wn_core_media_retarget(view->core)) {
            wn_core_build_display_list(view->core);
            view->upload_dirty = 1;
        }
    }
    list = wn_core_display_list(view->core);
    t_upload = wn_now_ms();
    if (view->upload_dirty) {
        if (view->ops->upload(view->renderer, list) != 0) {
            set_renderer_error(view, "display list upload failed");
            return WN_ERR_GPU;
        }
        view->upload_dirty = 0;
    }
    cpu_ms += wn_now_ms() - t_upload;

    if (view->ops->render(view->renderer, list) != 0) {
        set_renderer_error(view, "render/present failed");
        return WN_ERR_GPU;
    }
    if (view->ops->get_stats != NULL) {
        memset(&renderer_stats, 0, sizeof(renderer_stats));
        view->ops->get_stats(view->renderer, &renderer_stats);
        cpu_ms += renderer_stats.last_cpu_ms;
        view->stats.image_failures = renderer_stats.image_failures;
        /* A vsync Present blocks for roughly one refresh: use it as the
         * measured display period so the presenter's lead follows 120/144 Hz
         * panels instead of assuming 60. Offscreen/no-vsync renders report ~0
         * and keep the default. */
        if (renderer_stats.display_period_ms >= 4.0) {
            /* Measured refresh from the swapchain: the honest source. */
            view->stats.frame_period_ms = renderer_stats.display_period_ms;
        } else if (renderer_stats.last_present_ms >= 4.0) {
            /* Fallback when the backend has no frame statistics: a vsync
             * Present blocks for about one refresh. */
            if (view->stats.frame_period_ms <= 0.0) {
                view->stats.frame_period_ms = renderer_stats.last_present_ms;
            } else {
                view->stats.frame_period_ms =
                    view->stats.frame_period_ms * 0.9 +
                    renderer_stats.last_present_ms * 0.1;
            }
        }
        if (view->core != NULL && view->stats.frame_period_ms >= 4.0) {
            int64_t period_us = (int64_t)(view->stats.frame_period_ms * 1000.0);
            if (period_us != view->display_period_us) {
                /* The presenter uses the real refresh as its display lead. */
                wn_core_set_display_period(view->core, period_us);
                view->display_period_us = period_us;
            }
        }
    }
    t1 = wn_now_ms();
    if (!view->have_frame) {
        view->have_frame = 1;
        view->first_frame_ms = t1;
        view->stats.startup_ms = t1 - view->created_ms;
    }
    view->stats.frames += 1;
    view->stats.frame_total_ms += t1 - t0;
    view->stats.cpu_frame_total_ms += cpu_ms;
    view->stats.last_render_ms = t1 - t0;
    view->stats.last_layout_ms = wn_core_last_layout_ms(view->core);
    view_flush_media_events(view);
    return WN_OK;
}

int wn_view_needs_render(const wn_view *view)
{
    if (view == NULL || !view->loaded) {
        return 0;
    }
    if (view->width <= 0 || view->height <= 0) {
        return 0;
    }
    if (!view->have_frame || view->geometry_dirty || view->upload_dirty) {
        return 1;
    }
    if (wn_core_needs_layout(view->core) || wn_core_dirty(view->core) ||
        wn_core_media_dirty(view->core)) {
        return 1;
    }
    if (wn_core_media_active(view->core)) {
        return 1;
    }
    return 0;
}

int wn_view_frame_period_us(const wn_view *view)
{
    if (view == NULL || view->stats.frame_period_ms < 4.0) {
        return 0;
    }
    return (int)(view->stats.frame_period_ms * 1000.0);
}

int wn_view_get_stats(const wn_view *view, wn_view_stats *stats)
{
    if (view == NULL || stats == NULL) {
        return 1;
    }
    *stats = view->stats;
    return 0;
}

void wn_view_reset_stats(wn_view *view)
{
    if (view == NULL) {
        return;
    }
    memset(&view->stats, 0, sizeof(view->stats));
    view->have_frame = 0;
    view->first_frame_ms = 0.0;
    view->created_ms = wn_now_ms();
}

const char *wn_view_backend(const wn_view *view)
{
    static char backend[32];
    wn_renderer_info info;
    if (view == NULL || view->ops == NULL || view->renderer == NULL ||
        view->ops->get_info == NULL) {
        return NULL;
    }
    memset(&info, 0, sizeof(info));
    view->ops->get_info(view->renderer, &info);
    memcpy(backend, info.backend, sizeof(backend));
    backend[sizeof(backend) - 1] = '\0';
    return backend[0] != '\0' ? backend : NULL;
}

const char *wn_view_device(const wn_view *view)
{
    static char device[256];
    wn_renderer_info info;
    if (view == NULL || view->ops == NULL || view->renderer == NULL ||
        view->ops->get_info == NULL) {
        return NULL;
    }
    memset(&info, 0, sizeof(info));
    view->ops->get_info(view->renderer, &info);
    memcpy(device, info.device, sizeof(device));
    device[sizeof(device) - 1] = '\0';
    return device[0] != '\0' ? device : NULL;
}

int wn_view_render_width(const wn_view *view)
{
    return view != NULL ? view->width : 0;
}

int wn_view_render_height(const wn_view *view)
{
    return view != NULL ? view->height : 0;
}
