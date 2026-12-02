/*
 * internal.h - private surface of the D3D11 renderer backend.
 *
 * Shared only inside src/runtime/renderer/d3d11/. The public contract is
 * wn_renderer.h: no D3D11, DXGI or WIC type may cross the vtable.
 *
 * renderer.c is the single translation unit that includes <initguid.h>, so
 * every IID/CLSID used by the backend is defined there and the other modules
 * see the regular extern declarations from the SDK headers.
 */
#ifndef WN_RENDERER_D3D11_INTERNAL_H
#define WN_RENDERER_D3D11_INTERNAL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wincodec.h>

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wn_renderer.h"
#include "wn_internal.h"

_Static_assert(sizeof(wn_vertex) == 44, "wn_vertex must stay 44 bytes");
_Static_assert(offsetof(wn_vertex, rect) == 12, "shape rect offset");
_Static_assert(offsetof(wn_vertex, radius) == 28, "shape params offset");
_Static_assert(offsetof(wn_vertex, mode) == 40, "shape mode offset");
_Static_assert(sizeof(wn_glyph_vertex) == 20, "wn_glyph_vertex must stay 20 bytes");
_Static_assert(sizeof(wn_image_vertex) == 20, "wn_image_vertex must stay 20 bytes");

/* Decoded local image cached by path (PNG/JPEG via WIC -> RGBA8). */
typedef struct {
    char *path;
    ID3D11Texture2D *texture;
    ID3D11ShaderResourceView *view;
    int width;
    int height;
    size_t bytes;                 /* decoded RGBA bytes (LRU accounting) */
    unsigned long long last_used; /* monotonic touch counter */
    unsigned long long frame;     /* last frame that referenced the entry */
} WnD3D11Image;

/* One viewport-sized offscreen target for a nested group layer. */
typedef struct {
    ID3D11Texture2D *texture;
    ID3D11RenderTargetView *rtv;
    ID3D11ShaderResourceView *srv;
} WnD3D11LayerTarget;

/* E5a1 video texture ring: 4 reusable textures. `id` is the opaque handle
 * copied into wn_video_batch.texture; 0 means the slot is free. E5c adds a
 * second plane for NV12/P010 (R8+R8G8 / R16+R16G16) and keeps the decoder
 * surface referenced until the slot is reused. */
#define WN_D3D11_VIDEO_RING 4
#define WN_D3D11_VIDEO_IMPORTS 8

/* Gradient constants: kind/stop count/repeating, the axis, and eight stop
 * positions + colours as float4 rows (one 16-byte row per array element). */
#define WN_D3D11_GRADIENT_PARAMS_BYTES 288

typedef struct {
    uint64_t id;
    ID3D11Texture2D *texture;      /* plane 0, or the RGB output/import */
    ID3D11ShaderResourceView *view;
    ID3D11Texture2D *texture2;     /* plane 1 (NV12/P010), optional */
    ID3D11ShaderResourceView *view2;
    int width, height;             /* plane 0 dimensions */
    DXGI_FORMAT format;            /* plane 0 DXGI format */
    uint32_t pixel_format;         /* wn_pixel_format for the shader */
    uint32_t color;                /* WN_MEDIA_COLOR(...) at upload */
    int src_w, src_h;              /* visible (unrotated) source size */
    int tex_w, tex_h;              /* full texture size (crop) */
    int render_target;             /* BGRA slot used by the video processor */
    /* Decoder surface + view held until this slot is reused: queued GPU work
     * still reads them after import_native returns. */
    ID3D11Texture2D *import_texture;
    ID3D11VideoProcessorInputView *import_input;
    ID3D11VideoProcessorOutputView *output_view;
} WnD3D11VideoTexture;

typedef struct {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain1 *swapchain;
    DXGI_FORMAT format;
    D3D_FEATURE_LEVEL feature_level;
    int driver_hardware;
    int flip_model;
    UINT swapchain_flags;
    int offscreen;   /* 1 when rendering into a texture (no swapchain) */
    int width;
    int height;

    ID3D11Texture2D *backbuffer;
    ID3D11RenderTargetView *rtv;

    /* Group layers (blob v3 opacity): one pooled target per nesting depth. */
    WnD3D11LayerTarget *layer_targets;
    int layer_target_count;
    ID3D11VertexShader *composite_vs;
    ID3D11PixelShader *composite_ps;
    ID3D11BlendState *composite_blend;
    ID3D11Buffer *composite_params;

    ID3D11VertexShader *solid_vs;
    ID3D11PixelShader *solid_ps;
    ID3D11InputLayout *solid_layout;
    ID3D11Buffer *solid_buffer;
    UINT solid_capacity;

    /* Rounded shapes share the solid vertex buffer and stride; only the input
     * layout and the pixel shader differ (the SDF pass). */
    ID3D11VertexShader *shape_vs;
    ID3D11PixelShader *shape_ps;
    ID3D11InputLayout *shape_layout;

    /* Blob v10 gradients: the same vertex and SDF edge as a rounded shape, so
     * the shape VS/layout are reused; only the pixel shader and the per-quad
     * constant buffer (one gradient's stops + axis) are new. */
    ID3D11PixelShader *gradient_ps;
    ID3D11Buffer *gradient_params;

    ID3D11VertexShader *text_vs;
    ID3D11PixelShader *text_ps;
    ID3D11InputLayout *text_layout;
    ID3D11Buffer *text_buffer;
    UINT text_capacity;

    ID3D11VertexShader *image_vs;
    ID3D11PixelShader *image_ps;
    ID3D11InputLayout *image_layout;
    ID3D11Buffer *image_buffer;
    UINT image_capacity;

    ID3D11Texture2D *atlas_texture;
    ID3D11ShaderResourceView *atlas_view;
    int atlas_width;
    int atlas_height;
    const unsigned char *atlas_ptr;
    unsigned int atlas_serial;

    ID3D11SamplerState *sampler;
    ID3D11BlendState *blend;
    ID3D11RasterizerState *raster;

    WnD3D11Image *images;
    int image_count;
    int image_cache_capacity;
    size_t image_cache_bytes;
    size_t image_cache_budget;
    unsigned long long image_cache_tick;
    unsigned long long image_frame;
    IWICImagingFactory *wic;
    int com_initialized;

    /* E4 video sink: uploaded RGBA frames keyed by the opaque id handed to the
     * core. Distinct from the path-keyed image cache. */
    WnD3D11VideoTexture *videos;
    int video_count;
    int video_capacity;
    uint64_t next_video_id;
    uint32_t video_uploads;
    uint32_t video_imports;
    uint32_t video_dropped;
    uint32_t video_textures_created;
    uint32_t video_textures_reused;
    double video_last_upload_ms;

    /* E5c native import: a small pool for decoder-owned RGB surfaces. */
    WnD3D11VideoTexture *video_import_entries;
    int video_import_count;
    int video_import_capacity;

    /* YUV/RGBA video pipelines and per-draw constants. */
    ID3D11VertexShader *video_vs;
    ID3D11PixelShader *video_rgba_ps;
    ID3D11PixelShader *video_yuv_ps;
    ID3D11InputLayout *video_layout;
    ID3D11Buffer *video_params;

    /* D3D11VA import: the video processor converts NV12/P010 decoder
     * surfaces to an RGB renderer texture without a CPU readback. These are
     * NULL on devices without D3D11 video support (software path only). */
    ID3D11VideoDevice *video_device;
    ID3D11VideoContext *video_context;
    ID3D11VideoProcessorEnumerator *vp_enum;
    ID3D11VideoProcessor *vp;
    int vp_in_w, vp_in_h, vp_out_w, vp_out_h;
    DXGI_FORMAT vp_in_format;

    int uploaded_vertices;
    int uploaded_glyphs;
    int uploaded_images;

    /* Optional visual-check hook: WN_CAPTURE=<path> [WN_CAPTURE_FRAME=N]. */
    char capture_path[1024];
    int capture_frame;

    wn_renderer_info info;
    wn_renderer_stats stats;
    /* Display refresh measured from DXGI frame statistics (PresentCount vs
     * SyncQPCTime), not from how long Present blocked. */
    uint32_t last_present_count;
    uint64_t last_sync_qpc;
    double display_period_ms;
    char error[512];
} WnD3D11;

/* ----------------------------------------------------------- shared */

void wn_d3d11_set_error(WnD3D11 *gpu, const char *fmt, ...);
void wn_d3d11_release(IUnknown *object);

/* device.c: device, surface targets, frame buffers and the vtable entries. */
int wn_d3d11_init(void **out, const wn_surface_desc *surface, int width, int height);
void wn_d3d11_resize(void *context, int width, int height);
int wn_d3d11_create_render_target(WnD3D11 *gpu);
int wn_d3d11_ensure_buffer(WnD3D11 *gpu, ID3D11Buffer **buffer,
                           UINT *capacity, size_t needed);
int wn_d3d11_upload_vertices(WnD3D11 *gpu, ID3D11Buffer *buffer,
                             const void *data, size_t bytes);

/* pipelines.c */
int wn_d3d11_create_pipelines(WnD3D11 *gpu);

/* text.c */
int wn_d3d11_upload_atlas(WnD3D11 *gpu, const wn_atlas_view *atlas);

/* images.c */
size_t wn_d3d11_image_cache_budget_bytes(void);
void wn_d3d11_touch_frame_images(WnD3D11 *gpu, const wn_display_list *list);
WnD3D11Image *wn_d3d11_find_cached_image(WnD3D11 *gpu, const char *path);
WnD3D11Image *wn_d3d11_ensure_image_texture(WnD3D11 *gpu, const char *path);
void wn_d3d11_release_image_entry(WnD3D11Image *entry);

/* layers.c */
void wn_d3d11_release_layer_targets(WnD3D11 *gpu);
int wn_d3d11_ensure_layer_target(WnD3D11 *gpu, int depth);

/* draw.c */
int wn_d3d11_set_scissor(WnD3D11 *gpu, float x, float y, float w, float h);
/* Draws one solid vertex span, splitting it into plain-quad, rounded-shape and
 * gradient runs (all three share the vertex buffer and stride). `list` is
 * only read for the gradient descriptors, one per 6-vertex gradient quad. */
void wn_d3d11_draw_solid_span(WnD3D11 *gpu, const wn_display_list *list,
                              const wn_vertex *vertices, int first, int count);
void wn_d3d11_draw_paint_item(WnD3D11 *gpu, const wn_display_list *list,
                              const wn_paint_draw *draw);
int wn_d3d11_render_layered(WnD3D11 *gpu, const wn_display_list *list);

/* render.c */
int wn_d3d11_render(void *context, const wn_display_list *list);

/* readback.c */
int wn_d3d11_capture_backbuffer(WnD3D11 *gpu, const char *path);

/* video.c */
const wn_video_sink_ops *wn_d3d11_video_sink(void *context);
WnD3D11VideoTexture *wn_d3d11_video_texture_find(WnD3D11 *gpu, uint64_t id);
WnD3D11VideoTexture *wn_d3d11_video_free_slot(WnD3D11 *gpu);
uint64_t wn_d3d11_video_next_id(WnD3D11 *gpu);
int wn_d3d11_video_is_yuv(uint32_t pixel_format);
int wn_d3d11_video_ring_ensure(WnD3D11 *gpu, int width, int height,
                               uint32_t pixel_format, int render_target);
void wn_d3d11_video_params_update(WnD3D11 *gpu, uint32_t pixel_format,
                                  uint32_t color, uint32_t rotation_deg,
                                  int src_w, int src_h, int tex_w, int tex_h,
                                  int is_yuv);
void wn_d3d11_video_textures_destroy(WnD3D11 *gpu);
void wn_d3d11_video_imports_destroy(WnD3D11 *gpu);

/* video_import.c */
wn_media_status wn_d3d11_video_import_native(void *context,
                                             void *native_texture,
                                             uint32_t slice,
                                             const wn_video_frame *desc,
                                             uint64_t *out_texture);

/* renderer.c */
int wn_d3d11_upload(void *context, const wn_display_list *list);
void wn_d3d11_destroy(void *context);
const char *wn_d3d11_last_error(void *context);
void wn_d3d11_get_info(void *context, wn_renderer_info *info);
void wn_d3d11_get_stats(void *context, wn_renderer_stats *stats);
int wn_d3d11_readback(void *context, const char *path);
int wn_d3d11_image_cache_count(void *context);
long long wn_d3d11_image_cache_bytes(void *context);

#endif /* WN_RENDERER_D3D11_INTERNAL_H */
