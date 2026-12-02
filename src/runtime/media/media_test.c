/*
 * media_test.c - deterministic synthetic RGBA video provider (test only).
 *
 * Contract fixture for the session driver and the video sink:
 *   - 10 s, 30 fps, RGBA8, 320x180, monotonically increasing PTS;
 *   - eight color bars, the frame index encoded in ten 10x10 bit blocks at the
 *     top-left and a 24x20 marker that moves with the frame index;
 *   - seek accepts any PTS and places the next read on the frame at or before
 *     it (the runtime drops frames below the target);
 *   - every received frame owns its buffer through wn_frame_lease; release()
 *     is a plain free, exactly once.
 *
 * This file is never added to the product sources or CMake targets.
 */
#include <stdlib.h>
#include <string.h>

#include "media_test.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#define TEST_BAR_COUNT 8
#define TEST_BAR_WIDTH (WN_MEDIA_TEST_WIDTH / TEST_BAR_COUNT)
#define TEST_BIT_COUNT 10
#define TEST_BIT_SIZE 10
#define TEST_BIT_STEP 12
#define TEST_MARKER_W 24
#define TEST_MARKER_H 20

/* Outstanding leases. release() runs on the media thread (a dropped frame) or
 * on the UI thread (present/close), so the count is updated atomically: a
 * plain int loses updates when the two sides race and drifts below zero,
 * which made wn_media_test_live_frames() report a leak that did not exist
 * (docs/media-v1.md §3.6 rule 5 requires release() to be thread-safe). */
#if defined(_WIN32)
static volatile LONG g_live_frames = 0;
#else
/* Worker mode is Windows-only (session.c keeps the inline loop elsewhere), so
 * a lease is always taken and released on one thread. */
static int g_live_frames = 0;
#endif

static void test_live_add(int delta)
{
#if defined(_WIN32)
    if (delta > 0) {
        (void)InterlockedIncrement(&g_live_frames);
    } else {
        (void)InterlockedDecrement(&g_live_frames);
    }
#else
    g_live_frames += delta;
#endif
}

static int test_live_count(void)
{
#if defined(_WIN32)
    return (int)InterlockedCompareExchange(&g_live_frames, 0, 0);
#else
    return g_live_frames;
#endif
}

static int g_read_delay_ms = 0;
static uint32_t g_pixel_format = WN_PIXEL_RGBA8;
static uint32_t g_color = 0;
static uint32_t g_rotation_deg = 0;

static uint32_t test_default_color(void)
{
    return WN_MEDIA_COLOR(WN_MATRIX_BT709, WN_RANGE_FULL, WN_PRIMARIES_BT709,
                          WN_TRANSFER_SDR);
}

void wn_media_test_set_read_delay_ms(int delay_ms)
{
    g_read_delay_ms = delay_ms > 0 ? delay_ms : 0;
}

void wn_media_test_set_pixel_format(uint32_t format)
{
    if (format == WN_PIXEL_BGRA8 || format == WN_PIXEL_NV12 ||
        format == WN_PIXEL_P010) {
        g_pixel_format = format;
    } else {
        g_pixel_format = WN_PIXEL_RGBA8;
    }
}

void wn_media_test_set_color(uint32_t color)
{
    g_color = color;
}

void wn_media_test_set_rotation(uint32_t rotation_deg)
{
    g_rotation_deg = (rotation_deg == 90 || rotation_deg == 180 ||
                      rotation_deg == 270)
                         ? rotation_deg
                         : 0;
}

static int test_is_yuv(void)
{
    return g_pixel_format == WN_PIXEL_NV12 || g_pixel_format == WN_PIXEL_P010;
}

static int test_is_10bit(void)
{
    return g_pixel_format == WN_PIXEL_P010;
}

static uint32_t test_color(void)
{
    return g_color != 0 ? g_color : test_default_color();
}

static void test_matrix(double *kr, double *kb)
{
    uint32_t color = test_color();
    uint32_t matrix = color & 0xFFu;
    if (matrix == WN_MATRIX_BT601) {
        *kr = 0.299;
        *kb = 0.114;
    } else if (matrix == WN_MATRIX_BT2020_NCL) {
        *kr = 0.2627;
        *kb = 0.0593;
    } else {
        *kr = 0.2126;
        *kb = 0.0722;
    }
}

/* RGB (0..1) to YUV codes for the selected matrix/range/bit depth. */
static void test_encode(int index, int x, int y, int *y_code, int *u_code,
                        int *v_code)
{
    uint32_t argb = wn_media_test_pixel(index, x, y);
    double r = (double)((argb >> 16) & 0xFFu) / 255.0;
    double g = (double)((argb >> 8) & 0xFFu) / 255.0;
    double b = (double)(argb & 0xFFu) / 255.0;
    double kr;
    double kb;
    double kg;
    double luma;
    double cb;
    double cr;
    int limited = ((test_color() >> 8) & 0xFFu) != WN_RANGE_FULL;
    int is10 = test_is_10bit();
    double ymin = limited ? (is10 ? 64.0 : 16.0) : 0.0;
    double yspan = limited ? (is10 ? 876.0 : 219.0) : (is10 ? 1023.0 : 255.0);
    double ccenter = is10 ? 512.0 : 128.0;
    double cspan = limited ? (is10 ? 896.0 : 224.0) : (is10 ? 1023.0 : 255.0);
    int vmax = is10 ? 1023 : 255;

    test_matrix(&kr, &kb);
    kg = 1.0 - kr - kb;
    luma = kr * r + kg * g + kb * b;
    cb = (b - luma) / (2.0 * (1.0 - kb));
    cr = (r - luma) / (2.0 * (1.0 - kr));
    *y_code = (int)(ymin + yspan * luma + 0.5);
    *u_code = (int)(ccenter + cspan * cb + 0.5);
    *v_code = (int)(ccenter + cspan * cr + 0.5);
    if (*y_code < 0) *y_code = 0;
    if (*y_code > vmax) *y_code = vmax;
    if (*u_code < 0) *u_code = 0;
    if (*u_code > vmax) *u_code = vmax;
    if (*v_code < 0) *v_code = 0;
    if (*v_code > vmax) *v_code = vmax;
}

int64_t wn_media_test_pts_us(int frame_index)
{
    if (frame_index < 0) {
        frame_index = 0;
    }
    if (frame_index >= WN_MEDIA_TEST_FRAMES) {
        frame_index = WN_MEDIA_TEST_FRAMES - 1;
    }
    return (int64_t)frame_index * WN_MEDIA_TEST_DURATION_US /
           WN_MEDIA_TEST_FRAMES;
}

int64_t wn_media_test_duration_us(int frame_index)
{
    int64_t start = wn_media_test_pts_us(frame_index);
    int64_t end = (frame_index + 1 >= WN_MEDIA_TEST_FRAMES)
                      ? WN_MEDIA_TEST_DURATION_US
                      : wn_media_test_pts_us(frame_index + 1);
    return end - start;
}

static uint32_t bar_color(int bar)
{
    static const uint32_t colors[TEST_BAR_COUNT] = {
        0xFFFFFFFFu, /* white */
        0xFFFFFF00u, /* yellow */
        0xFF00FFFFu, /* cyan */
        0xFF00FF00u, /* green */
        0xFFFF00FFu, /* magenta */
        0xFFFF0000u, /* red */
        0xFF0000FFu, /* blue */
        0xFF000000u  /* black */
    };
    return colors[bar % TEST_BAR_COUNT];
}

uint32_t wn_media_test_pixel(int frame_index, int x, int y)
{
    int bar;
    int marker_x;
    if (frame_index < 0) {
        frame_index = 0;
    }
    if (frame_index >= WN_MEDIA_TEST_FRAMES) {
        frame_index = WN_MEDIA_TEST_FRAMES - 1;
    }
    if (x < 0 || x >= WN_MEDIA_TEST_WIDTH ||
        y < 0 || y >= WN_MEDIA_TEST_HEIGHT) {
        return 0;
    }
    /* Frame index in the top-left bit blocks. */
    if (y < TEST_BIT_SIZE) {
        int bit = x / TEST_BIT_STEP;
        if (bit < TEST_BIT_COUNT &&
            x - bit * TEST_BIT_STEP < TEST_BIT_SIZE) {
            return ((frame_index >> bit) & 1) ? 0xFFFFFFFFu : 0xFF000000u;
        }
    }
    /* Moving marker near the bottom edge. */
    marker_x = frame_index * (WN_MEDIA_TEST_WIDTH - TEST_MARKER_W) /
               (WN_MEDIA_TEST_FRAMES - 1);
    if (x >= marker_x && x < marker_x + TEST_MARKER_W &&
        y >= WN_MEDIA_TEST_HEIGHT - TEST_MARKER_H &&
        y < WN_MEDIA_TEST_HEIGHT) {
        return 0xFFFF8000u; /* orange, unlike every bar */
    }
    bar = x / TEST_BAR_WIDTH;
    return bar_color(bar);
}

/* ------------------------------------------------------------- provider */

typedef struct {
    int next_frame; /* index of the next packet read() */
    int pending;    /* decoded frame waiting for receive_video, -1 none */
    int closed;
} TestSession;

static void test_release(void *context, void *object)
{
    (void)context;
    if (object != NULL) {
        free(object);
        test_live_add(-1);
    }
}

int wn_media_test_live_frames(void)
{
    return test_live_count();
}

static void test_caps(void *context, wn_media_caps *out)
{
    (void)context;
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->flags = WN_MEDIA_CAP_SEEK;
    out->containers = WN_MEDIA_BIT(WN_CONTAINER_MP4);
    out->video_codecs = WN_MEDIA_BIT(WN_CODEC_H264);
    out->pixel_formats = WN_MEDIA_BIT(WN_PIXEL_RGBA8) |
                         WN_MEDIA_BIT(WN_PIXEL_BGRA8) |
                         WN_MEDIA_BIT(WN_PIXEL_NV12) |
                         WN_MEDIA_BIT(WN_PIXEL_P010);
    out->max_video_width = 1920;
    out->max_video_height = 1080;
}

static void fill_stream(wn_media_stream_info *stream)
{
    memset(stream, 0, sizeof(*stream));
    stream->struct_size = (uint32_t)sizeof(*stream);
    stream->type = WN_STREAM_VIDEO;
    stream->codec = WN_CODEC_H264;
    stream->index = 0;
    stream->duration_us = WN_MEDIA_TEST_DURATION_US;
    stream->width = WN_MEDIA_TEST_WIDTH;
    stream->height = WN_MEDIA_TEST_HEIGHT;
    stream->display_width = (g_rotation_deg == 90 || g_rotation_deg == 270)
                                ? WN_MEDIA_TEST_HEIGHT
                                : WN_MEDIA_TEST_WIDTH;
    stream->display_height = (g_rotation_deg == 90 || g_rotation_deg == 270)
                                 ? WN_MEDIA_TEST_WIDTH
                                 : WN_MEDIA_TEST_HEIGHT;
    stream->rotation_deg = g_rotation_deg;
    stream->color = test_color();
}

static wn_media_status test_probe(void *context, const char *path_utf8,
                                  wn_media_info *out)
{
    (void)context;
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        return WN_MEDIA_IO;
    }
    if (out == NULL) {
        return WN_MEDIA_OK;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->flags = WN_MEDIA_INFO_SEEKABLE;
    out->container = WN_CONTAINER_MP4;
    out->stream_count = 1;
    out->duration_us = WN_MEDIA_TEST_DURATION_US;
    fill_stream(&out->video);
    return WN_MEDIA_OK;
}

static wn_media_status test_open(void *context, const wn_media_open_desc *desc,
                                 wn_media_session **out_session)
{
    TestSession *session;
    (void)context;
    if (out_session == NULL || desc == NULL || desc->path_utf8 == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (desc->allowed_formats != 0 &&
        (desc->allowed_formats & WN_MEDIA_BIT(g_pixel_format)) == 0) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    session = (TestSession *)calloc(1, sizeof(*session));
    if (session == NULL) {
        return WN_MEDIA_OOM;
    }
    session->pending = -1;
    *out_session = (wn_media_session *)session;
    return WN_MEDIA_OK;
}

static wn_media_status test_streams(void *context, wn_media_session *session,
                                    wn_media_stream_info *out, uint32_t capacity,
                                    uint32_t *out_count)
{
    (void)context;
    (void)session;
    if (out_count != NULL) {
        *out_count = capacity > 0 ? 1u : 0u;
    }
    if (out != NULL && capacity > 0) {
        fill_stream(&out[0]);
    }
    return WN_MEDIA_OK;
}

static wn_media_status test_read(void *context, wn_media_session *session,
                                 wn_media_packet *out)
{
    TestSession *state = (TestSession *)session;
    (void)context;
    if (state == NULL || out == NULL || state->closed) {
        return WN_MEDIA_CANCELLED;
    }
    if (g_read_delay_ms > 0) {
#if defined(_WIN32)
        Sleep((DWORD)g_read_delay_ms);
#endif
    }
    if (state->next_frame >= WN_MEDIA_TEST_FRAMES) {
        return WN_MEDIA_EOF;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->stream = 0;
    out->type = WN_STREAM_VIDEO;
    out->flags = state->next_frame == 0 ? WN_PACKET_KEY : 0u;
    out->pts_us = wn_media_test_pts_us(state->next_frame);
    out->duration_us = wn_media_test_duration_us(state->next_frame);
    out->token = (void *)(uintptr_t)(state->next_frame + 1);
    state->next_frame += 1;
    return WN_MEDIA_OK;
}

static wn_media_status test_seek(void *context, wn_media_session *session,
                                 int64_t pts_us, uint32_t flags)
{
    TestSession *state = (TestSession *)session;
    (void)context;
    (void)flags;
    if (state == NULL || state->closed) {
        return WN_MEDIA_CANCELLED;
    }
    if (pts_us < 0) {
        pts_us = 0;
    }
    if (pts_us > WN_MEDIA_TEST_DURATION_US) {
        pts_us = WN_MEDIA_TEST_DURATION_US;
    }
    /* Frame at or before the target: the runtime drops frames < target. */
    state->next_frame = (int)(pts_us * WN_MEDIA_TEST_FRAMES /
                              WN_MEDIA_TEST_DURATION_US);
    if (state->next_frame >= WN_MEDIA_TEST_FRAMES) {
        state->next_frame = WN_MEDIA_TEST_FRAMES - 1;
    }
    state->pending = -1;
    return WN_MEDIA_OK;
}

static wn_media_status test_decode(void *context, wn_media_session *session,
                                   const wn_media_packet *packet)
{
    TestSession *state = (TestSession *)session;
    int index;
    (void)context;
    if (state == NULL || packet == NULL || state->closed) {
        return WN_MEDIA_CANCELLED;
    }
    index = (int)(uintptr_t)packet->token - 1;
    if (index < 0 || index >= WN_MEDIA_TEST_FRAMES) {
        return WN_MEDIA_CORRUPT;
    }
    state->pending = index;
    return WN_MEDIA_OK;
}

static wn_media_status test_receive_video(void *context,
                                          wn_media_session *session,
                                          wn_video_frame *out)
{
    TestSession *state = (TestSession *)session;
    unsigned char *pixels;
    int x, y;
    (void)context;
    if (state == NULL || out == NULL || state->closed) {
        return WN_MEDIA_CANCELLED;
    }
    if (state->pending < 0) {
        return WN_MEDIA_AGAIN;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->format = g_pixel_format;
    out->coded_width = WN_MEDIA_TEST_WIDTH;
    out->coded_height = WN_MEDIA_TEST_HEIGHT;
    out->display_width = (g_rotation_deg == 90 || g_rotation_deg == 270)
                             ? WN_MEDIA_TEST_HEIGHT
                             : WN_MEDIA_TEST_WIDTH;
    out->display_height = (g_rotation_deg == 90 || g_rotation_deg == 270)
                              ? WN_MEDIA_TEST_WIDTH
                              : WN_MEDIA_TEST_HEIGHT;
    out->rotation_deg = g_rotation_deg;
    out->color = test_color();

    if (test_is_yuv()) {
        int is10 = test_is_10bit();
        int pw = (WN_MEDIA_TEST_WIDTH + 1) / 2;
        int ph = (WN_MEDIA_TEST_HEIGHT + 1) / 2;
        int y_stride = is10 ? WN_MEDIA_TEST_WIDTH * 2 : WN_MEDIA_TEST_WIDTH;
        int uv_stride = is10 ? pw * 4 : pw * 2;
        size_t y_size = (size_t)y_stride * WN_MEDIA_TEST_HEIGHT;
        size_t uv_size = (size_t)uv_stride * (size_t)ph;
        pixels = (unsigned char *)calloc(1, y_size + uv_size);
        if (pixels == NULL) {
            return WN_MEDIA_OOM;
        }
        for (y = 0; y < WN_MEDIA_TEST_HEIGHT; ++y) {
            for (x = 0; x < WN_MEDIA_TEST_WIDTH; ++x) {
                int yc, uc, vc;
                test_encode(state->pending, x, y, &yc, &uc, &vc);
                if (is10) {
                    ((uint16_t *)(pixels + (size_t)y * (size_t)y_stride))[x] =
                        (uint16_t)(yc << 6);
                } else {
                    pixels[(size_t)y * (size_t)y_stride + (size_t)x] =
                        (unsigned char)yc;
                }
            }
        }
        for (y = 0; y < ph; ++y) {
            for (x = 0; x < pw; ++x) {
                int yc, uc, vc;
                /* Chroma comes from the top-left pixel of the 2x2 block, which
                 * is the pixel the color probes read. */
                test_encode(state->pending, x * 2, y * 2, &yc, &uc, &vc);
                if (is10) {
                    uint16_t *row =
                        (uint16_t *)(pixels + y_size + (size_t)y * (size_t)uv_stride);
                    row[x * 2] = (uint16_t)(uc << 6);
                    row[x * 2 + 1] = (uint16_t)(vc << 6);
                } else {
                    unsigned char *row = pixels + y_size +
                                         (size_t)y * (size_t)uv_stride;
                    row[x * 2] = (unsigned char)uc;
                    row[x * 2 + 1] = (unsigned char)vc;
                }
            }
        }
        out->planes = 2;
        out->plane[0].data = pixels;
        out->plane[0].stride = y_stride;
        out->plane[0].width = WN_MEDIA_TEST_WIDTH;
        out->plane[0].height = WN_MEDIA_TEST_HEIGHT;
        out->plane[1].data = pixels + y_size;
        out->plane[1].stride = uv_stride;
        out->plane[1].width = pw;
        out->plane[1].height = ph;
    } else {
        pixels = (unsigned char *)malloc((size_t)WN_MEDIA_TEST_WIDTH *
                                         WN_MEDIA_TEST_HEIGHT * 4u);
        if (pixels == NULL) {
            return WN_MEDIA_OOM;
        }
        for (y = 0; y < WN_MEDIA_TEST_HEIGHT; ++y) {
            uint32_t *row = (uint32_t *)(pixels +
                                         (size_t)y * WN_MEDIA_TEST_WIDTH *
                                             4u);
            for (x = 0; x < WN_MEDIA_TEST_WIDTH; ++x) {
                /* The helper returns 0xAARRGGBB. RGBA memory is R,G,B,A; the
                 * BGRA path stores B,G,R,A so the same picture exercises both. */
                uint32_t argb = wn_media_test_pixel(state->pending, x, y);
                if (g_pixel_format == WN_PIXEL_BGRA8) {
                    row[x] = argb; /* 0xAARRGGBB is B,G,R,A in memory */
                } else {
                    row[x] = ((argb >> 16) & 0xFFu) | (argb & 0xFF00u) |
                             ((argb & 0xFFu) << 16) | (argb & 0xFF000000u);
                }
            }
        }
        out->planes = 1;
        out->plane[0].data = pixels;
        out->plane[0].stride = WN_MEDIA_TEST_WIDTH * 4;
        out->plane[0].width = WN_MEDIA_TEST_WIDTH;
        out->plane[0].height = WN_MEDIA_TEST_HEIGHT;
    }
    out->pts_us = wn_media_test_pts_us(state->pending);
    out->duration_us = wn_media_test_duration_us(state->pending);
    out->flags = 0;
    out->native_texture = NULL;
    out->native_kind = WN_NATIVE_NONE;
    out->native_slice = 0;
    out->lease.object = pixels;
    out->lease.release = test_release;
    out->lease.context = NULL;
    test_live_add(1);
    state->pending = -1;
    return WN_MEDIA_OK;
}

static wn_media_status test_receive_audio(void *context,
                                          wn_media_session *session,
                                          wn_audio_frame *out)
{
    (void)context;
    (void)session;
    (void)out;
    return WN_MEDIA_AGAIN;
}

static wn_media_status test_flush(void *context, wn_media_session *session)
{
    TestSession *state = (TestSession *)session;
    (void)context;
    if (state != NULL) {
        state->pending = -1;
    }
    return WN_MEDIA_OK;
}

static wn_media_status test_close(void *context, wn_media_session *session)
{
    (void)context;
    if (session != NULL) {
        TestSession *state = (TestSession *)session;
        state->closed = 1;
        free(state);
    }
    return WN_MEDIA_OK;
}

static void test_destroy(void *context)
{
    (void)context;
}

static const wn_media_provider_ops g_test_ops = {
    (uint32_t)sizeof(wn_media_provider_ops),
    WN_MEDIA_ABI_VERSION,
    "test",
    test_caps,
    test_probe,
    test_open,
    test_streams,
    test_read,
    test_seek,
    test_decode,
    test_receive_video,
    test_receive_audio,
    test_flush,
    test_close,
    test_destroy
};

const wn_media_provider_ops *wn_media_test_ops(void)
{
    return &g_test_ops;
}
