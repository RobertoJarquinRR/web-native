/*
 * lifecycle.c - embedded view creation, teardown and document attachment.
 *
 * One surface decides window vs offscreen; the backend is chosen from
 * WN_RENDERER (d3d11|wgpu|auto) and the core is owned or borrowed. Replacing
 * the document builds a fresh core while the view keeps its IME, media
 * providers, sink and clock, and teardown is deferred while a dispatch is on
 * the stack.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "view_internal.h"


void view_mark_geometry(wn_view *view)
{
    view->geometry_dirty = 1;
}

/* Actual teardown. wn_view_destroy() defers it while dispatch_depth > 0. */
void view_free(wn_view *view)
{
    /* Sessions own provider handles and renderer textures: close them while
     * both the core and the backend are still alive. */
    if (view->core != NULL) {
        wn_core_media_shutdown(view->core);
        wn_core_set_media_sink(view->core, NULL, NULL);
    }
    if (view->ops != NULL && view->renderer != NULL) {
        view->ops->destroy(view->renderer);
    }
    if (view->owns_core) {
        wn_core_destroy(view->core);
    }
    if (view->document != NULL) {
        wn_document_release((wn_document *)view->document);
    }
    wn_free_(view->html);
    wn_free_(view->base_url);
    wn_free_(view->css);
    wn_free_(view->value_scratch);
    wn_free_(view->text_scratch);
    free(view->media_providers);
    /* E7b: parsed sidecars belong to the view, after every session is gone. */
    view_subtitles_reset(view);
    free(view);
}

/* -------------------------------------------------- renderer selection */
/*
 * Default on Windows: D3D11 hardware (the Intel/AMD/NVIDIA D3D11 driver is
 * present even when the machine's D3D12 support is missing), falling back to
 * wgpu if init fails. WN_RENDERER=d3d11|wgpu|auto overrides the choice for
 * A/B testing; an explicit value is strict so a test can prove one backend.
 */
static int view_candidates(const wn_renderer_ops **out, int capacity, int *strict)
{
    const char *choice = getenv("WN_RENDERER");
    int count = 0;

    *strict = 0;
    if (choice != NULL && choice[0] != '\0' && strcmp(choice, "auto") != 0) {
        if (strcmp(choice, "d3d11") == 0) {
#if defined(_WIN32)
            if (count < capacity) out[count++] = wn_renderer_d3d11();
            *strict = 1;
            return count;
#else
            fprintf(stderr, "wn_view: WN_RENDERER=d3d11 is only available on Windows\n");
            return 0;
#endif
        }
        if (strcmp(choice, "wgpu") == 0) {
            if (count < capacity) out[count++] = wn_renderer_wgpu();
            *strict = 1;
            return count;
        }
        fprintf(stderr, "wn_view: unknown WN_RENDERER='%s' (expected d3d11|wgpu|auto); "
                        "using auto\n", choice);
    }

#if defined(_WIN32)
    if (count < capacity) out[count++] = wn_renderer_d3d11();
#endif
    if (count < capacity) out[count++] = wn_renderer_wgpu();
    return count;
}

static int view_init_renderer(wn_view *view, const wn_surface_desc *surface,
                              int width, int height, char *errors, size_t errors_cap)
{
    const wn_renderer_ops *candidates[3];
    int strict = 0;
    int count;
    int i;

    count = view_candidates(candidates, 3, &strict);
    errors[0] = '\0';
    for (i = 0; i < count; ++i) {
        const wn_renderer_ops *ops = candidates[i];
        void *renderer = NULL;
        if (ops == NULL || ops->init == NULL) {
            continue;
        }
        if (ops->init(&renderer, surface, width, height) == 0 && renderer != NULL) {
            view->ops = ops;
            view->renderer = renderer;
            return 0;
        }
        {
            const char *detail = ops->last_error != NULL
                                     ? ops->last_error(renderer)
                                     : NULL;
            size_t used = strlen(errors);
            snprintf(errors + used, errors_cap - used, "%s%s: %s",
                     used > 0 ? "; " : "", ops->name,
                     detail != NULL ? detail : "init failed");
        }
        if (renderer != NULL && ops->destroy != NULL) {
            ops->destroy(renderer);
        }
        if (strict) {
            break;
        }
    }
    return 1;
}

/* Common constructor: the surface decides window vs offscreen. */
static wn_view *view_create_with_surface(const wn_surface_desc *surface,
                                         int32_t width, int32_t height,
                                         wn_core *borrowed_core)
{
    wn_view *view;
    char renderer_errors[512];

    view = (wn_view *)calloc(1, sizeof(*view));
    if (view == NULL) {
        wn_set_error("wn_view_create: out of memory");
        return NULL;
    }
    if (borrowed_core != NULL) {
        view->core = borrowed_core;
        view->owns_core = 0;
    } else {
        view->core = wn_core_create(wn_document_builtin());
        view->owns_core = 1;
    }
    if (view->core == NULL) {
        char detail[512];
        snprintf(detail, sizeof(detail), "%s",
                 wn_last_error() != NULL ? wn_last_error() : "core creation failed");
        wn_set_error("wn_view_create: %s", detail);
        free(view);
        return NULL;
    }
    view->native_window = surface->handle;
    view->width = width;
    view->height = height;
    view->dpi_scale = 1.0f;
    view->created_ms = wn_now_ms();

    if (view_init_renderer(view, surface, width, height, renderer_errors,
                           sizeof(renderer_errors)) != 0) {
        wn_set_error("wn_view_create: renderer init failed: %s",
                     renderer_errors[0] != '\0' ? renderer_errors : "unknown");
        wn_core_destroy(view->core);
        free(view);
        return NULL;
    }
    wn_core_resize(view->core, width, height);
    view_install_media(view, view->core);
    view->geometry_dirty = 1;
    view->upload_dirty = 1;
    return view;
}

wn_view *wn_view_create(void *native_window_handle, int32_t width, int32_t height,
                        uint32_t flags)
{
    wn_surface_desc surface;

    wn_clear_error();
    if (native_window_handle == NULL) {
        wn_set_error("wn_view_create: native_window_handle is NULL");
        return NULL;
    }
    if (width <= 0 || height <= 0) {
        wn_set_error("wn_view_create: width/height must be positive (got %dx%d)",
                     (int)width, (int)height);
        return NULL;
    }
    if (flags != WN_FLAG_NONE) {
        wn_set_error("wn_view_create: flags must be 0 (got 0x%X)", (unsigned)flags);
        return NULL;
    }
    memset(&surface, 0, sizeof(surface));
    surface.kind = WN_SURFACE_HWND;
    surface.handle = native_window_handle;
    surface.instance_handle = NULL;
    surface.width = width;
    surface.height = height;
    return view_create_with_surface(&surface, width, height, NULL);
}

wn_view *wn_view_create_with_core(void *native_window_handle, wn_core *core,
                                  int32_t width, int32_t height)
{
    wn_surface_desc surface;

    wn_clear_error();
    if (native_window_handle == NULL || core == NULL) {
        wn_set_error("wn_view_create_with_core: window and core are required");
        return NULL;
    }
    if (width <= 0 || height <= 0) {
        wn_set_error("wn_view_create_with_core: bad size %dx%d", (int)width, (int)height);
        return NULL;
    }
    memset(&surface, 0, sizeof(surface));
    surface.kind = WN_SURFACE_HWND;
    surface.handle = native_window_handle;
    surface.instance_handle = NULL;
    surface.width = width;
    surface.height = height;
    return view_create_with_surface(&surface, width, height, core);
}

wn_view *wn_view_create_offscreen_with_core(wn_core *core, int32_t width, int32_t height)
{
    wn_surface_desc surface;

    wn_clear_error();
    if (core == NULL) {
        wn_set_error("wn_view_create_offscreen_with_core: core is NULL");
        return NULL;
    }
    if (width <= 0 || height <= 0) {
        wn_set_error("wn_view_create_offscreen_with_core: bad size %dx%d",
                     (int)width, (int)height);
        return NULL;
    }
    memset(&surface, 0, sizeof(surface));
    surface.kind = WN_SURFACE_OFFSCREEN;
    surface.handle = NULL;
    surface.instance_handle = NULL;
    surface.width = width;
    surface.height = height;
    return view_create_with_surface(&surface, width, height, core);
}

wn_view *wn_view_create_offscreen(int32_t width, int32_t height)
{
    wn_surface_desc surface;

    wn_clear_error();
    if (width <= 0 || height <= 0) {
        wn_set_error("wn_view_create_offscreen: width/height must be positive (got %dx%d)",
                     (int)width, (int)height);
        return NULL;
    }
    memset(&surface, 0, sizeof(surface));
    surface.kind = WN_SURFACE_OFFSCREEN;
    surface.handle = NULL;
    surface.instance_handle = NULL;
    surface.width = width;
    surface.height = height;
    return view_create_with_surface(&surface, width, height, NULL);
}

/* Replace the compiled document: fresh core, previous one released; the view
 * keeps its own reference and reuses a document the new core already holds. */
int wn_view_replace_document(wn_view *view, wn_document *document)
{
    wn_core *core;
    char *focus_name = NULL;
    int restore_focus = 0;
    struct wn_media_registry *moved_registry = NULL;

    if (view == NULL || document == NULL) {
        wn_set_error("wn_view_replace_document: view and document are required");
        return 1;
    }
    /* Remember the focused field by name: the replacement core has fresh node
     * indices, so an index would point at the wrong node (or a dead slot). */
    if (view->core != NULL) {
        int focused = wn_core_input_focused(view->core);
        if (focused >= 0) {
            const char *name = wn_core_node_name(view->core, focused);
            if (name != NULL) {
                focus_name = wn_strdup_(name);
                restore_focus = focus_name != NULL;
            }
        }
    }
    core = wn_core_create(document);
    if (core == NULL) {
        char detail[512];
        snprintf(detail, sizeof(detail), "%s",
                 wn_last_error() != NULL ? wn_last_error() : "cannot build a core");
        wn_set_error("wn_view_replace_document: %s", detail);
        wn_free_(focus_name);
        return 1;
    }
    if (view->owns_core && view->core != NULL) {
        /* Close sessions and release their textures before the old core and
         * its renderer-side ids go away. */
        wn_core_media_shutdown(view->core);
        wn_core_set_media_sink(view->core, NULL, NULL);
        /* The registry belongs to the view, not to one core: move it before
         * destroying the old core so provider contexts are not destroyed and
         * later reused. */
        moved_registry = wn_core_detach_media_registry(view->core);
        /* The old core blurs its platform IME in wn_core_destroy(). */
        wn_core_destroy(view->core);
    } else if (view->core != NULL) {
        /* Borrowed core: release the platform IME even though the caller keeps
         * ownership of the core itself. */
        wn_core_media_shutdown(view->core);
        wn_core_set_media_sink(view->core, NULL, NULL);
        wn_core_ime_abort(view->core);
    }
    if (view->document != NULL) {
        wn_document_release((wn_document *)view->document);
    }
    /* E7b: node handles (and therefore every subtitle record) belong to the
     * old core. Tracks are host state like sessions, so a replacement starts
     * with none and the app re-adds its sidecars. */
    view_subtitles_reset(view);
    wn_document_retain(document);
    view->core = core;
    view->document = document;
    view->owns_core = 1;
    view->loaded = 1;
    /* The view size is authoritative; a blob compiled at another viewport must
     * not leave the new core laid out for the wrong surface. */
    wn_core_resize(core, view->width, view->height);
    /* ABI v7 regression: the backend belongs to the view, so the new core must
     * receive it before any focus is restored or reported to the platform. */
    wn_core_set_ime(core, view->ime_ops, view->ime_context);
    /* ABI v8: the video sink and injected clock also belong to the view. */
    view_install_media(view, core);
    /* ABI v8: the registry belongs to the view, so a fresh core gets every
     * explicit provider back (media_null is created by the core itself). */
    if (moved_registry != NULL) {
        wn_core_attach_media_registry(core, moved_registry);
    } else {
        view_media_provider_restore(view);
    }
    if (restore_focus) {
        int node = wn_core_find_node(core, focus_name);
        if (node >= 0 && wn_core_focus_input_at_end(core, node) >= 0) {
            view->geometry_dirty = 1;
        }
    }
    wn_free_(focus_name);
    view->geometry_dirty = 1;
    view->upload_dirty = 1;
    return 0;
}

wn_status wn_view_load(wn_view *view, const char *html_utf8,
                       const char *base_url, const char *css_utf8)
{
    char *html;
    char *base = NULL;
    char *css = NULL;

    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_load: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (html_utf8 == NULL) {
        wn_set_error("wn_view_load: html_utf8 is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    html = wn_strdup_(html_utf8);
    if (html == NULL) {
        wn_set_error("wn_view_load: out of memory copying html");
        return WN_ERR_OUT_OF_MEMORY;
    }
    if (base_url != NULL) {
        base = wn_strdup_(base_url);
        if (base == NULL) {
            wn_free_(html);
            wn_set_error("wn_view_load: out of memory copying base_url");
            return WN_ERR_OUT_OF_MEMORY;
        }
    }
    if (css_utf8 != NULL) {
        css = wn_strdup_(css_utf8);
        if (css == NULL) {
            wn_free_(html);
            wn_free_(base);
            wn_set_error("wn_view_load: out of memory copying css");
            return WN_ERR_OUT_OF_MEMORY;
        }
    }

    wn_free_(view->html);
    wn_free_(view->base_url);
    wn_free_(view->css);
    view->html = html;
    view->base_url = base;
    view->css = css;
    view->loaded = 1;
    view->closed = 0;

    /* v0 attaches the compiled R2 document. The strings are retained as the
     * document source/diagnostics until a real runtime parser exists. */
    wn_core_resize(view->core, view->width, view->height);
    wn_core_relayout(view->core);
    view->geometry_dirty = 1;
    view->upload_dirty = 1;
    return WN_OK;
}

wn_status wn_view_on_event(wn_view *view, wn_event_cb callback, void *userdata)
{
    wn_clear_error();
    if (view == NULL) {
        wn_set_error("wn_view_on_event: view is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    view->callback = callback;
    view->userdata = userdata;
    return WN_OK;
}

void wn_view_destroy(wn_view *view)
{
    if (view == NULL) {
        return;
    }
    wn_clear_error();
    if (view->destroy_pending) {
        return; /* already scheduled at the end of the dispatch */
    }
    if (view->dispatch_depth > 0) {
        /* A callback may destroy the view (or its app) while the dispatch is
         * still using the struct. Mark it and let wn_view_event() free it once
         * the outermost dispatch returns. */
        view->dispatch_destroyed = 1;
        view->destroy_pending = 1;
        return;
    }
    view_free(view);
}
