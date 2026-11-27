/*
 * media_mf.c - Media Foundation H.264/HEVC video provider (E5a, Windows).
 *
 * docs/media-v1.md §7.4: the system decoder is an optional capability, not a
 * link-time dependency of the core. The provider runs every operation on the
 * caller's thread; in product builds that is the per-session media thread, and
 * MFStartup/CoInitializeEx happen there, before the first SourceReader.
 *
 * E5a1 pipeline:
 *   MFCreateSourceReaderFromURL -> FIRST_VIDEO_STREAM only -> current media
 *   type MFVideoFormat_RGB32 (BGRA in memory) -> BGRA8 frame uploaded directly
 *   by the D3D11 sink. Frames are copied into a per-session pool of reusable
 *   buffers; receive_video() leases one and release() returns it, so playback
 *   has no per-frame malloc/free and no RGB->RGBA channel swap.
 *
 * Hardware decode is requested first (MF_SOURCE_READER_DISABLE_DXVA is not
 * set). If the reader cannot open or the first sample fails, the session is
 * rebuilt in software mode once. WN_MEDIA_MF_SOFTWARE=1 forces the software
 * path for A/B measurements.
 *
 * Audio is deselected and ignored (E5b). No FFmpeg, no custom decoder, no
 * public ABI change.
 */
#include "media_mf.h"

#if !defined(_WIN32)

const wn_media_provider_ops *wn_media_mf_ops(void)
{
    return NULL;
}

void *wn_media_mf_context(void)
{
    return NULL;
}

int wn_media_mf_available(void)
{
    return 0;
}

int wn_media_mf_hardware_active(void)
{
    return 0;
}

int wn_media_mf_fallback_count(void)
{
    return 0;
}

void wn_media_mf_pool_stats(int *allocs, int *reuses)
{
    if (allocs != NULL) {
        *allocs = 0;
    }
    if (reuses != NULL) {
        *reuses = 0;
    }
}

wn_media_status wn_media_mf_snapshot_file(const char *path_utf8,
                                          int64_t position_us,
                                          int32_t max_width,
                                          int32_t max_height,
                                          wn_video_frame *out_frame)
{
    (void)path_utf8;
    (void)position_us;
    (void)max_width;
    (void)max_height;
    (void)out_frame;
    return WN_MEDIA_UNSUPPORTED_CONTAINER;
}

void wn_media_mf_snapshot_stats(int *created, int *released)
{
    if (created != NULL) {
        *created = 0;
    }
    if (released != NULL) {
        *released = 0;
    }
}

#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wn_internal.h"
#include "wn_media.h"

/* 6 queued + 1 presented + a small safety margin. */
#define MF_POOL_MAX 12

typedef struct {
    int com_owned;
    int mf_started;
} MfRuntime;

/* Decoded-frame buffer pool. Reference counted so a lease released after
 * close() cannot touch freed memory: the session holds one ref and every
 * in-flight frame holds another. Guarded by a critical section because the
 * worker produces and the UI releases. */
typedef struct {
    CRITICAL_SECTION lock;
    int refs;
    int count;
    size_t bytes;
    unsigned char *buffers[MF_POOL_MAX];
    int free_slot[MF_POOL_MAX];
} MfPool;

typedef struct {
    IMFSourceReader *reader;
    wchar_t *path;          /* owned; needed for a software fallback reopen */
    wn_media_info info;
    IMFSample *sample;      /* pending sample returned by read() */
    int64_t pts_us;
    int64_t duration_us;
    unsigned char *decoded; /* BGRA8 produced by decode(), owned until receive */
    int width;              /* display width (native, cropped) */
    int height;             /* display height */
    int coded_width;        /* decoder surface width (may be aligned) */
    int coded_height;       /* decoder surface height (may be aligned) */
    int stride;             /* signed: negative means bottom-up */
    int eos;
    int com_owned;
    int mf_started;
    int hardware;           /* 1 = DXVA requested and accepted by open */
    int frames_read;
    int fallbacks;
    int64_t last_read_pts_us; /* last sample handed to read() */
    MfPool *pool;
} MfSession;

static volatile LONG g_mf_hardware_active = 0;
static volatile LONG g_mf_fallbacks = 0;
static volatile LONG g_mf_pool_allocs = 0;
static volatile LONG g_mf_pool_reuses = 0;
static volatile LONG g_mf_read_count = 0;
static volatile LONG g_mf_read_ms_x1000 = 0;
static volatile LONG g_mf_read_worst_x1000 = 0;
static volatile LONG g_mf_snap_created = 0;
static volatile LONG g_mf_snap_released = 0;

void wn_media_mf_timing_stats(double *read_last_ms, double *read_worst_ms)
{
    if (read_last_ms != NULL) {
        *read_last_ms = (double)g_mf_read_ms_x1000 / 1000.0;
    }
    if (read_worst_ms != NULL) {
        *read_worst_ms = (double)g_mf_read_worst_x1000 / 1000.0;
    }
}

int wn_media_mf_hardware_active(void)
{
    return (int)g_mf_hardware_active;
}

int wn_media_mf_fallback_count(void)
{
    return (int)g_mf_fallbacks;
}

void wn_media_mf_pool_stats(int *allocs, int *reuses)
{
    if (allocs != NULL) {
        *allocs = (int)g_mf_pool_allocs;
    }
    if (reuses != NULL) {
        *reuses = (int)g_mf_pool_reuses;
    }
}

/* Snapshot leases are the only heap object the one-shot path owns. The suite
 * compares created/released to prove every call releases exactly once. */
void wn_media_mf_snapshot_stats(int *created, int *released)
{
    if (created != NULL) {
        *created = (int)g_mf_snap_created;
    }
    if (released != NULL) {
        *released = (int)g_mf_snap_released;
    }
}

/* ------------------------------------------------------------- runtime */

static int mf_enter(MfRuntime *rt)
{
    HRESULT hr;
    memset(rt, 0, sizeof(*rt));
    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        rt->com_owned = 1;
    } else if (hr != RPC_E_CHANGED_MODE) {
        return 0;
    }
    hr = MFStartup(MF_VERSION, 0 /* full: local file handlers + work queues */);
    if (FAILED(hr)) {
        if (rt->com_owned) {
            CoUninitialize();
        }
        rt->com_owned = 0;
        return 0;
    }
    rt->mf_started = 1;
    return 1;
}

static void mf_leave(MfRuntime *rt)
{
    if (rt->mf_started) {
        MFShutdown();
        rt->mf_started = 0;
    }
    if (rt->com_owned) {
        CoUninitialize();
        rt->com_owned = 0;
    }
}

static wn_media_status mf_status(HRESULT hr)
{
    if (hr == E_OUTOFMEMORY) {
        return WN_MEDIA_OOM;
    }
    if (hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE ||
        hr == MF_E_INVALIDMEDIATYPE || hr == MF_E_UNSUPPORTED_SCHEME) {
        return WN_MEDIA_UNSUPPORTED_CONTAINER;
    }
    if (hr == MF_E_TOPO_CODEC_NOT_FOUND || hr == MF_E_NO_MORE_TYPES) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
        hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND) ||
        hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) || hr == E_ACCESSDENIED) {
        return WN_MEDIA_IO;
    }
    return WN_MEDIA_INTERNAL;
}

static wchar_t *mf_wide_path(const char *path)
{
    int length = (int)strlen(path);
    int wide_length = MultiByteToWideChar(CP_UTF8, 0, path, length, NULL, 0);
    wchar_t *wide;
    if (wide_length <= 0) {
        return NULL;
    }
    wide = (wchar_t *)malloc(((size_t)wide_length + 1u) * sizeof(wchar_t));
    if (wide == NULL) {
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, 0, path, length, wide, wide_length);
    wide[wide_length] = L'\0';
    return wide;
}

static uint32_t mf_container_from_path(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (dot == NULL) {
        return WN_CONTAINER_UNKNOWN;
    }
    if (_stricmp(dot, ".mp4") == 0 || _stricmp(dot, ".m4v") == 0 ||
        _stricmp(dot, ".mov") == 0) {
        return WN_CONTAINER_MP4;
    }
    if (_stricmp(dot, ".mkv") == 0 || _stricmp(dot, ".webm") == 0) {
        return WN_CONTAINER_MKV;
    }
    if (_stricmp(dot, ".avi") == 0) {
        return WN_CONTAINER_AVI;
    }
    return WN_CONTAINER_UNKNOWN;
}

static uint32_t mf_codec_from_guid(const GUID *subtype)
{
    if (IsEqualGUID(subtype, &MFVideoFormat_H264)) {
        return WN_CODEC_H264;
    }
    if (IsEqualGUID(subtype, &MFVideoFormat_HEVC)) {
        return WN_CODEC_HEVC;
    }
    if (IsEqualGUID(subtype, &MFVideoFormat_VP90)) {
        return WN_CODEC_VP9;
    }
    return WN_CODEC_UNKNOWN;
}

static void mf_init_info(wn_media_info *info, const char *path)
{
    memset(info, 0, sizeof(*info));
    info->struct_size = (uint32_t)sizeof(*info);
    info->container = mf_container_from_path(path);
    info->video.struct_size = (uint32_t)sizeof(info->video);
    info->audio.struct_size = (uint32_t)sizeof(info->audio);
}

/* MFGetAttributeSize is an inline SDK helper; read the packed UINT64 directly
 * so the C build does not depend on its inline linkage. */
static void mf_frame_size(IMFMediaType *type, UINT32 *width, UINT32 *height)
{
    UINT64 packed = 0;
    *width = 0;
    *height = 0;
    if (type != NULL &&
        SUCCEEDED(type->lpVtbl->GetUINT64(type, &MF_MT_FRAME_SIZE, &packed))) {
        *width = (UINT32)(packed >> 32);
        *height = (UINT32)(packed & 0xFFFFFFFFu);
    }
}

static int mf_software_forced(void)
{
    const char *value = getenv("WN_MEDIA_MF_SOFTWARE");
    return value != NULL && value[0] != '\0' && strcmp(value, "0") != 0;
}

/* Creates a source reader with the video processor enabled so the color
 * converter can output RGB32. `hardware` leaves DXVA enabled; software sets
 * MF_SOURCE_READER_DISABLE_DXVA so a broken driver can always fall back.
 * `advanced` asks for the newer video processor, which is what makes
 * MF_MT_FRAME_SIZE scaling reliable for the one-shot snapshot path. */
static HRESULT mf_create_reader_ex(const wchar_t *path, int hardware,
                                   int advanced, IMFSourceReader **out)
{
    IMFAttributes *attributes = NULL;
    HRESULT hr = MFCreateAttributes(&attributes, advanced ? 4 : 3);
    if (SUCCEEDED(hr) && attributes != NULL) {
        /* The two video-processing switches are mutually exclusive:
         * advanced processing implies the video processor and rejects a
         * simultaneous legacy ENABLE_VIDEO_PROCESSING. */
        if (advanced) {
            attributes->lpVtbl->SetUINT32(
                attributes, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING,
                TRUE);
        } else {
            attributes->lpVtbl->SetUINT32(
                attributes, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
        /* Hardware mode leaves DXVA enabled and asks for hardware transforms;
         * software mode disables DXVA explicitly. A driver that cannot open in
         * hardware mode gets one automatic software retry per session. */
        attributes->lpVtbl->SetUINT32(
            attributes, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS,
            hardware ? TRUE : FALSE);
        if (!hardware) {
            attributes->lpVtbl->SetUINT32(
                attributes, &MF_SOURCE_READER_DISABLE_DXVA, TRUE);
        }
    }
    hr = MFCreateSourceReaderFromURL(path, attributes, out);
    if (attributes != NULL) {
        attributes->lpVtbl->Release(attributes);
    }
    return hr;
}

static HRESULT mf_create_reader(const wchar_t *path, int hardware,
                                IMFSourceReader **out)
{
    return mf_create_reader_ex(path, hardware, 0, out);
}

/* Deselects every stream, then selects only the first video stream. */
static HRESULT mf_select_video(IMFSourceReader *reader)
{
    HRESULT hr = reader->lpVtbl->SetStreamSelection(
        reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(hr)) {
        return hr;
    }
    return reader->lpVtbl->SetStreamSelection(
        reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
}

/* Fills container/duration/stream info from the native video type. */
static wn_media_status mf_read_info(IMFSourceReader *reader, const char *path,
                                    wn_media_info *out)
{
    IMFMediaType *native = NULL;
    PROPVARIANT duration;
    HRESULT hr;
    GUID subtype;
    UINT32 width = 0;
    UINT32 height = 0;
    int64_t duration_us = 0;

    mf_init_info(out, path);

    memset(&duration, 0, sizeof(duration));
    if (SUCCEEDED(reader->lpVtbl->GetPresentationAttribute(
            reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION,
            &duration))) {
        if (duration.vt == VT_UI8) {
            duration_us = (int64_t)(duration.uhVal.QuadPart / 10);
        }
    }

    hr = reader->lpVtbl->GetNativeMediaType(
        reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native);
    if (FAILED(hr) || native == NULL) {
        return WN_MEDIA_UNSUPPORTED_CODEC; /* no video stream */
    }
    memset(&subtype, 0, sizeof(subtype));
    hr = native->lpVtbl->GetGUID(native, &MF_MT_SUBTYPE, &subtype);
    if (FAILED(hr)) {
        native->lpVtbl->Release(native);
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    mf_frame_size(native, &width, &height);
    native->lpVtbl->Release(native);
    if (width == 0 || height == 0) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    out->flags = WN_MEDIA_INFO_SEEKABLE;
    out->stream_count = 1;
    out->duration_us = duration_us;
    out->video.type = WN_STREAM_VIDEO;
    out->video.codec = mf_codec_from_guid(&subtype);
    out->video.index = 0;
    out->video.duration_us = duration_us;
    out->video.width = (int32_t)width;
    out->video.height = (int32_t)height;
    out->video.display_width = (int32_t)width;
    out->video.display_height = (int32_t)height;
    out->video.rotation_deg = 0; /* content rotation is E5c */
    out->video.color = WN_MEDIA_COLOR(WN_MATRIX_BT709, WN_RANGE_FULL,
                                       WN_PRIMARIES_BT709, WN_TRANSFER_SDR);
    return WN_MEDIA_OK;
}

/* Refreshes the current-type width/stride after a type change. */
static void mf_refresh_current(MfSession *state)
{
    IMFMediaType *current = NULL;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 stride = 0;
    if (FAILED(state->reader->lpVtbl->GetCurrentMediaType(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
            &current)) ||
        current == NULL) {
        return;
    }
    mf_frame_size(current, &width, &height);
    if (width > 0 && height > 0) {
        state->coded_width = (int)width;
        state->coded_height = (int)height;
    }
    if (SUCCEEDED(current->lpVtbl->GetUINT32(current, &MF_MT_DEFAULT_STRIDE,
                                             &stride)) &&
        (int32_t)stride != 0) {
        state->stride = (int32_t)stride;
    } else {
        state->stride = state->coded_width * 4;
    }
    {
        int abs_stride = state->stride < 0 ? -state->stride : state->stride;
        if (abs_stride < state->coded_width * 4) {
            state->stride = state->coded_width * 4;
        }
    }
    current->lpVtbl->Release(current);
}

/* Negotiates RGB32 (BGRA memory layout). ARGB32 is the only driver fallback. */
static HRESULT mf_set_bgra_output(MfSession *state)
{
    IMFMediaType *type = NULL;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr) || type == NULL) {
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }
    type->lpVtbl->SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    /* MF_MT_DEFAULT_STRIDE is read-only on the negotiated type; setting it on
     * the proposal makes SetCurrentMediaType fail with MF_E_INVALIDMEDIATYPE.
     * The video processor may hand back bottom-up rows, so mf_convert keeps
     * handling a negative stride. */
    type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    hr = state->reader->lpVtbl->SetCurrentMediaType(
        state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type);
    if (FAILED(hr)) {
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_ARGB32);
        hr = state->reader->lpVtbl->SetCurrentMediaType(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL,
            type);
    }
    type->lpVtbl->Release(type);
    return hr;
}

/* --------------------------------------------------------------- pool */

static MfPool *mf_pool_create(size_t bytes)
{
    MfPool *pool = (MfPool *)calloc(1, sizeof(*pool));
    if (pool == NULL) {
        return NULL;
    }
    InitializeCriticalSection(&pool->lock);
    pool->refs = 1;
    pool->bytes = bytes;
    return pool;
}

static void mf_pool_unref(MfPool *pool)
{
    int destroy;
    int i;
    if (pool == NULL) {
        return;
    }
    EnterCriticalSection(&pool->lock);
    pool->refs -= 1;
    destroy = pool->refs <= 0;
    LeaveCriticalSection(&pool->lock);
    if (!destroy) {
        return;
    }
    for (i = 0; i < pool->count; ++i) {
        free(pool->buffers[i]);
    }
    DeleteCriticalSection(&pool->lock);
    free(pool);
}

static unsigned char *mf_pool_acquire(MfPool *pool)
{
    unsigned char *buffer = NULL;
    int i;
    if (pool == NULL) {
        return NULL;
    }
    EnterCriticalSection(&pool->lock);
    for (i = 0; i < pool->count; ++i) {
        if (!pool->free_slot[i]) {
            continue;
        }
        pool->free_slot[i] = 0;
        pool->refs += 1;
        buffer = pool->buffers[i];
        InterlockedIncrement(&g_mf_pool_reuses);
        break;
    }
    if (buffer == NULL && pool->count < MF_POOL_MAX) {
        buffer = (unsigned char *)malloc(pool->bytes);
        if (buffer != NULL) {
            i = pool->count;
            pool->buffers[i] = buffer;
            pool->free_slot[i] = 0;
            pool->count += 1;
            pool->refs += 1;
            InterlockedIncrement(&g_mf_pool_allocs);
        }
    }
    LeaveCriticalSection(&pool->lock);
    return buffer;
}

static void mf_pool_release(MfPool *pool, void *buffer)
{
    int destroy = 0;
    int found = 0;
    int count = 0;
    int i;
    if (buffer == NULL) {
        return;
    }
    if (pool == NULL) {
        free(buffer);
        return;
    }
    EnterCriticalSection(&pool->lock);
    count = pool->count;
    for (i = 0; i < count; ++i) {
        if (pool->buffers[i] != buffer) {
            continue;
        }
        pool->free_slot[i] = 1;
        pool->refs -= 1;
        destroy = pool->refs <= 0;
        found = 1;
        break;
    }
    LeaveCriticalSection(&pool->lock);
    if (!found) {
        free(buffer); /* not a pooled buffer (defensive) */
        return;
    }
    if (destroy) {
        for (i = 0; i < count; ++i) {
            free(pool->buffers[i]);
        }
        DeleteCriticalSection(&pool->lock);
        free(pool);
    }
}

/* --------------------------------------------------------------- caps */

static void mf_caps(void *context, wn_media_caps *out)
{
    (void)context;
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->flags = WN_MEDIA_CAP_ASYNC | WN_MEDIA_CAP_SEEK;
    out->containers = WN_MEDIA_BIT(WN_CONTAINER_MP4) |
                      WN_MEDIA_BIT(WN_CONTAINER_MKV) |
                      WN_MEDIA_BIT(WN_CONTAINER_AVI);
    out->video_codecs = WN_MEDIA_BIT(WN_CODEC_H264) |
                        WN_MEDIA_BIT(WN_CODEC_HEVC);
    out->pixel_formats = WN_MEDIA_BIT(WN_PIXEL_RGBA8) |
                         WN_MEDIA_BIT(WN_PIXEL_BGRA8);
    out->max_video_width = 4096;
    out->max_video_height = 4096;
}

/* --------------------------------------------------------------- probe */

static wn_media_status mf_probe(void *context, const char *path_utf8,
                                wn_media_info *out)
{
    MfRuntime rt;
    IMFSourceReader *reader = NULL;
    wchar_t *wide;
    HRESULT hr;
    wn_media_status status;
    (void)context;

    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        return WN_MEDIA_IO;
    }
    if (!mf_enter(&rt)) {
        return WN_MEDIA_INTERNAL;
    }
    wide = mf_wide_path(path_utf8);
    if (wide == NULL) {
        mf_leave(&rt);
        return WN_MEDIA_IO;
    }
    /* Metadata probe: no need to spin up a hardware decoder. */
    hr = mf_create_reader(wide, 0, &reader);
    free(wide);
    if (FAILED(hr) || reader == NULL) {
        mf_leave(&rt);
        return mf_status(hr);
    }
    hr = mf_select_video(reader);
    if (FAILED(hr)) {
        reader->lpVtbl->Release(reader);
        mf_leave(&rt);
        return mf_status(hr);
    }
    status = mf_read_info(reader, path_utf8, out);
    reader->lpVtbl->Release(reader);
    mf_leave(&rt);
    return status;
}

/* ----------------------------------------------------------- snapshot */

/* One-shot extraction is bounded work: even a 4K 30 fps file needs well under
 * a thousand samples for the GOP containing the target. The cap is a guard
 * against a malformed timeline, never a normal path. */
#define MF_SNAP_MAX_READS 100000
#define MF_SNAP_MAX_DIM 16384
/* A target at/past the duration seeks one second early so the last GOP still
 * decodes and EOS yields the last frame. */
#define MF_SNAP_TAIL_US 1000000

typedef struct {
    unsigned char *pixels; /* malloc'ed BGRA8, owned by the lease */
} MfSnapLease;

static void mf_snap_release(void *context, void *object)
{
    MfSnapLease *lease = (MfSnapLease *)object;
    (void)context;
    if (lease != NULL) {
        free(lease->pixels);
        free(lease);
        InterlockedIncrement(&g_mf_snap_released);
    }
}

/* Output size inside max_width x max_height, preserving aspect and never
 * upscaling. 0 means "unconstrained on that axis"; both 0 is native. */
static void mf_snap_target_dims(int native_w, int native_h, int32_t max_width,
                                int32_t max_height, int *out_w, int *out_h)
{
    int64_t limit_w;
    int64_t limit_h;
    int64_t width;
    int64_t height;

    *out_w = native_w;
    *out_h = native_h;
    if (native_w <= 0 || native_h <= 0) {
        return;
    }
    limit_w = max_width > 0 ? (int64_t)max_width : (int64_t)native_w;
    limit_h = max_height > 0 ? (int64_t)max_height : (int64_t)native_h;
    if (limit_w >= native_w && limit_h >= native_h) {
        return; /* native size; never upscale */
    }
    if (limit_w * (int64_t)native_h <= limit_h * (int64_t)native_w) {
        width = limit_w;
        height = ((int64_t)native_h * limit_w + native_w / 2) / native_w;
    } else {
        height = limit_h;
        width = ((int64_t)native_w * limit_h + native_h / 2) / native_h;
    }
    if (width < 1) {
        width = 1;
    }
    if (height < 1) {
        height = 1;
    }
    if (width > native_w) {
        width = native_w;
    }
    if (height > native_h) {
        height = native_h;
    }
    *out_w = (int)width;
    *out_h = (int)height;
}

/* Width/height/default stride of the negotiated RGB32 output type. */
static int mf_snap_current(IMFSourceReader *reader, int *width, int *height,
                           int *stride)
{
    IMFMediaType *current = NULL;
    UINT32 w = 0;
    UINT32 h = 0;
    UINT32 s = 0;
    int abs_stride;

    if (FAILED(reader->lpVtbl->GetCurrentMediaType(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current)) ||
        current == NULL) {
        return 0;
    }
    mf_frame_size(current, &w, &h);
    if (w == 0 || h == 0) {
        current->lpVtbl->Release(current);
        return 0;
    }
    if (SUCCEEDED(current->lpVtbl->GetUINT32(current, &MF_MT_DEFAULT_STRIDE,
                                             &s)) &&
        (int32_t)s != 0) {
        *stride = (int)(int32_t)s;
    } else {
        *stride = (int)w * 4;
    }
    current->lpVtbl->Release(current);
    abs_stride = *stride < 0 ? -*stride : *stride;
    if (abs_stride < (int)w * 4) {
        *stride = (int)w * 4;
    }
    *width = (int)w;
    *height = (int)h;
    return 1;
}

/* Resolves the effective source geometry, tolerating a buffer shorter than the
 * negotiated stride/height (same defensive rule as mf_convert). */
static int mf_snap_source(IMFSourceReader *reader, DWORD length, int *width,
                          int *height, int *stride)
{
    int w = 0;
    int h = 0;
    int s = 0;
    int abs_stride;
    int row;

    if (!mf_snap_current(reader, &w, &h, &s)) {
        return 0;
    }
    row = w * 4;
    abs_stride = s < 0 ? -s : s;
    if (abs_stride < row || (DWORD)(abs_stride * h) > length) {
        abs_stride = row;
        s = row;
        if ((DWORD)(row * h) > length) {
            h = (int)(length / (DWORD)row);
            if (h <= 0) {
                return 0;
            }
        }
    }
    *width = w;
    *height = h;
    *stride = s;
    return 1;
}

/* Top-down BGRA8 copy with alpha forced opaque. The RGB32 surface may be
 * macroblock-aligned, so `coded_h` is the buffer row count and `src_h` the
 * visible rows; a negative stride means the visible rows are the last ones in
 * memory (the aligned padding sits at the start). A size change runs a box
 * (area-average) downscale, which is the high-quality fallback when the video
 * processor refuses MF_MT_FRAME_SIZE. */
static int mf_snap_blit(const unsigned char *data, int src_w, int src_h,
                        int coded_h, int stride, int dst_w, int dst_h,
                        unsigned char *dst)
{
    int abs_stride = stride < 0 ? -stride : stride;
    int src_row = src_w * 4;
    int x;
    int y;

    if (src_w == dst_w && src_h == dst_h) {
        for (y = 0; y < dst_h; ++y) {
            const unsigned char *src =
                stride < 0
                    ? data + (size_t)(coded_h - 1 - y) * (size_t)abs_stride
                    : data + (size_t)y * (size_t)abs_stride;
            unsigned char *row = dst + (size_t)y * (size_t)src_row;
            memcpy(row, src, (size_t)src_row);
            for (x = 0; x < dst_w; ++x) {
                row[x * 4 + 3] = 255u;
            }
        }
        return 1;
    }
    for (y = 0; y < dst_h; ++y) {
        int y0 = (int)((int64_t)y * src_h / dst_h);
        int y1 = (int)((int64_t)(y + 1) * src_h / dst_h);
        int sy;
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        if (y1 > src_h) {
            y1 = src_h;
        }
        for (x = 0; x < dst_w; ++x) {
            int x0 = (int)((int64_t)x * src_w / dst_w);
            int x1 = (int)((int64_t)(x + 1) * src_w / dst_w);
            uint64_t sum_b = 0;
            uint64_t sum_g = 0;
            uint64_t sum_r = 0;
            uint64_t count = 0;
            int sx;
            unsigned char *out;
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            if (x1 > src_w) {
                x1 = src_w;
            }
            for (sy = y0; sy < y1; ++sy) {
                const unsigned char *src =
                    stride < 0
                        ? data + (size_t)(coded_h - 1 - sy) * (size_t)abs_stride
                        : data + (size_t)sy * (size_t)abs_stride;
                const unsigned char *p = src + (size_t)x0 * 4u;
                int span = x1 - x0;
                for (sx = 0; sx < span; ++sx) {
                    sum_b += p[0];
                    sum_g += p[1];
                    sum_r += p[2];
                    p += 4;
                }
                count += (uint64_t)span;
            }
            out = dst + ((size_t)y * (size_t)dst_w + (size_t)x) * 4u;
            out[0] = (unsigned char)((sum_b + count / 2u) / count);
            out[1] = (unsigned char)((sum_g + count / 2u) / count);
            out[2] = (unsigned char)((sum_r + count / 2u) / count);
            out[3] = 255u;
        }
    }
    return 1;
}

/* Copies one sample into a fresh BGRA8 frame and fills out_frame. */
static wn_media_status mf_snap_emit(IMFSourceReader *reader, IMFSample *sample,
                                    LONGLONG timestamp, LONGLONG duration,
                                    int eos, int native_w, int native_h,
                                    int32_t max_width, int32_t max_height,
                                    wn_video_frame *out)
{
    IMFMediaBuffer *buffer = NULL;
    BYTE *data = NULL;
    DWORD length = 0;
    DWORD count = 0;
    int release_buffer = 0;
    int coded_w = 0;
    int coded_h = 0;
    int stride = 0;
    int display_w = 0;
    int display_h = 0;
    int dst_w = 0;
    int dst_h = 0;
    unsigned char *pixels = NULL;
    MfSnapLease *lease = NULL;
    wn_media_status status = WN_MEDIA_CORRUPT;
    HRESULT hr;

    if (sample == NULL) {
        return WN_MEDIA_CORRUPT;
    }
    /* One-buffer samples are the common case: skip ConvertToContiguousBuffer. */
    if (SUCCEEDED(sample->lpVtbl->GetBufferCount(sample, &count)) && count == 1) {
        hr = sample->lpVtbl->GetBufferByIndex(sample, 0, &buffer);
        if (SUCCEEDED(hr) && buffer != NULL) {
            release_buffer = 1;
        } else {
            buffer = NULL;
        }
    }
    if (buffer == NULL) {
        hr = sample->lpVtbl->ConvertToContiguousBuffer(sample, &buffer);
        release_buffer = 1;
    }
    if (buffer == NULL) {
        return WN_MEDIA_CORRUPT;
    }
    hr = buffer->lpVtbl->Lock(buffer, &data, NULL, &length);
    if (FAILED(hr) || data == NULL) {
        if (release_buffer) {
            buffer->lpVtbl->Release(buffer);
        }
        return WN_MEDIA_CORRUPT;
    }
    if (!mf_snap_source(reader, length, &coded_w, &coded_h, &stride)) {
        goto unlock;
    }
    /* The RGB32 surface can be macroblock-aligned (1080 -> 1088). When the
     * negotiated size is the native one, the visible frame is the container's
     * display size and the extra rows are cropped. A negotiated smaller size is
     * the video processor's scaled output and is already the visible frame. */
    if (native_w > 0 && native_h > 0 && coded_w >= native_w &&
        coded_h >= native_h) {
        display_w = native_w;
        display_h = native_h;
    } else {
        display_w = coded_w;
        display_h = coded_h;
    }
    mf_snap_target_dims(display_w, display_h, max_width, max_height, &dst_w,
                        &dst_h);
    if (dst_w <= 0 || dst_h <= 0 || dst_w > MF_SNAP_MAX_DIM ||
        dst_h > MF_SNAP_MAX_DIM) {
        goto unlock;
    }
    pixels = (unsigned char *)malloc((size_t)dst_w * (size_t)dst_h * 4u);
    lease = (MfSnapLease *)calloc(1, sizeof(*lease));
    if (pixels == NULL || lease == NULL) {
        free(pixels);
        free(lease);
        status = WN_MEDIA_OOM;
        goto unlock;
    }
    if (!mf_snap_blit(data, display_w, display_h, coded_h, stride, dst_w, dst_h,
                      pixels)) {
        free(pixels);
        free(lease);
        goto unlock;
    }
    lease->pixels = pixels;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->format = WN_PIXEL_BGRA8;
    out->coded_width = dst_w;
    out->coded_height = dst_h;
    out->display_width = dst_w;
    out->display_height = dst_h;
    out->rotation_deg = 0;
    out->planes = 1;
    out->plane[0].data = pixels;
    out->plane[0].stride = dst_w * 4;
    out->plane[0].width = dst_w;
    out->plane[0].height = dst_h;
    out->pts_us = (int64_t)(timestamp / 10);
    out->duration_us = (int64_t)(duration / 10);
    out->flags = eos ? WN_FRAME_EOS : 0u;
    out->color = WN_MEDIA_COLOR(WN_MATRIX_BT709, WN_RANGE_FULL,
                                WN_PRIMARIES_BT709, WN_TRANSFER_SDR);
    out->native_texture = NULL;
    out->native_kind = WN_NATIVE_NONE;
    out->native_slice = 0;
    out->lease.object = lease;
    out->lease.release = mf_snap_release;
    out->lease.context = NULL;
    InterlockedIncrement(&g_mf_snap_created);
    status = WN_MEDIA_OK;
unlock:
    buffer->lpVtbl->Unlock(buffer);
    if (release_buffer) {
        buffer->lpVtbl->Release(buffer);
    }
    return status;
}

/* Reads until the first sample at/after the target. The previous sample is
 * retained so EOS can return the last available frame; on a normal hit the
 * retained sample is released. */
static wn_media_status mf_snap_read(IMFSourceReader *reader,
                                    int64_t position_us, int native_w,
                                    int native_h, int32_t max_width,
                                    int32_t max_height, wn_video_frame *out)
{
    IMFSample *hold = NULL;
    LONGLONG hold_ts = 0;
    LONGLONG hold_duration = 0;
    wn_media_status status = WN_MEDIA_CORRUPT;
    int guard;

    for (guard = 0; guard < MF_SNAP_MAX_READS; ++guard) {
        IMFSample *sample = NULL;
        DWORD actual = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        LONGLONG duration = 0;
        HRESULT hr = reader->lpVtbl->ReadSample(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &actual,
            &flags, &timestamp, &sample);

        if (FAILED(hr)) {
            wn_media_status mapped = mf_status(hr);
            if (sample != NULL) {
                sample->lpVtbl->Release(sample);
            }
            status = mapped == WN_MEDIA_INTERNAL ? WN_MEDIA_CORRUPT : mapped;
            goto done;
        }
        if (sample != NULL) {
            if (FAILED(sample->lpVtbl->GetSampleDuration(sample, &duration))) {
                duration = 0;
            }
            if (position_us <= 0 ||
                (int64_t)(timestamp / 10) >= position_us) {
                status = mf_snap_emit(
                    reader, sample, timestamp, duration,
                    (flags & (DWORD)MF_SOURCE_READERF_ENDOFSTREAM) != 0 ? 1 : 0,
                    native_w, native_h, max_width, max_height, out);
                sample->lpVtbl->Release(sample);
                goto done;
            }
            if (hold != NULL) {
                hold->lpVtbl->Release(hold);
            }
            hold = sample;
            hold_ts = timestamp;
            hold_duration = duration;
        }
        if ((flags & (DWORD)MF_SOURCE_READERF_ERROR) != 0) {
            status = WN_MEDIA_CORRUPT;
            goto done;
        }
        if ((flags & (DWORD)MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            if (hold == NULL) {
                status = WN_MEDIA_CORRUPT;
                goto done;
            }
            status = mf_snap_emit(reader, hold, hold_ts, hold_duration, 1,
                                  native_w, native_h, max_width, max_height,
                                  out);
            goto done;
        }
    }
    status = WN_MEDIA_CORRUPT;
done:
    if (hold != NULL) {
        hold->lpVtbl->Release(hold);
    }
    return status;
}

/* Negotiates RGB32 at the requested size. A video processor that refuses the
 * scale is retried at native size and the caller scales in C. ARGB32 is the
 * same memory layout and the only fallback, as in mf_set_bgra_output. */
static HRESULT mf_snap_set_output(IMFSourceReader *reader, UINT32 width,
                                  UINT32 height, int use_size)
{
    IMFMediaType *type = NULL;
    HRESULT hr = MFCreateMediaType(&type);

    if (FAILED(hr) || type == NULL) {
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }
    type->lpVtbl->SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    if (use_size) {
        UINT64 packed = ((UINT64)width << 32) | (UINT64)height;
        type->lpVtbl->SetUINT64(type, &MF_MT_FRAME_SIZE, packed);
    }
    hr = reader->lpVtbl->SetCurrentMediaType(
        reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type);
    if (FAILED(hr)) {
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_ARGB32);
        hr = reader->lpVtbl->SetCurrentMediaType(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type);
    }
    type->lpVtbl->Release(type);
    return hr;
}

static wn_media_status mf_snap_run(const char *path_utf8, int hardware,
                                   int64_t position_us, int32_t max_width,
                                   int32_t max_height, wn_video_frame *out_frame)
{
    MfRuntime rt;
    IMFSourceReader *reader = NULL;
    wchar_t *wide = NULL;
    wn_media_info info;
    wn_media_status status;
    HRESULT hr;
    int native_w;
    int native_h;
    int request_w;
    int request_h;

    if (!mf_enter(&rt)) {
        return WN_MEDIA_INTERNAL;
    }
    wide = mf_wide_path(path_utf8);
    if (wide == NULL) {
        mf_leave(&rt);
        return WN_MEDIA_IO;
    }
    hr = mf_create_reader_ex(wide, hardware, 1, &reader);
    free(wide);
    if (getenv("WN_MEDIA_LOG") != NULL) {
        printf("mf: snap open hardware=%d hr=0x%08lx reader=%p\n", hardware,
               (unsigned long)hr, (void *)reader);
    }
    if (FAILED(hr) || reader == NULL) {
        mf_leave(&rt);
        return mf_status(hr);
    }
    hr = mf_select_video(reader);
    if (FAILED(hr)) {
        if (getenv("WN_MEDIA_LOG") != NULL) {
            printf("mf: snap select hr=0x%08lx\n", (unsigned long)hr);
        }
        reader->lpVtbl->Release(reader);
        mf_leave(&rt);
        return mf_status(hr);
    }
    status = mf_read_info(reader, path_utf8, &info);
    if (getenv("WN_MEDIA_LOG") != NULL) {
        printf("mf: snap info status=%d %dx%d dur=%lld\n", (int)status,
               info.video.width, info.video.height,
               (long long)info.duration_us);
    }
    if (status != WN_MEDIA_OK) {
        goto done;
    }
    native_w = info.video.width;
    native_h = info.video.height;
    if (native_w <= 0 || native_h <= 0) {
        status = WN_MEDIA_UNSUPPORTED_CODEC;
        goto done;
    }
    mf_snap_target_dims(native_w, native_h, max_width, max_height, &request_w,
                        &request_h);
    hr = mf_snap_set_output(reader, (UINT32)request_w, (UINT32)request_h,
                            request_w != native_w || request_h != native_h);
    if (getenv("WN_MEDIA_LOG") != NULL) {
        printf("mf: snap set_output %dx%d hr=0x%08lx\n", request_w, request_h,
               (unsigned long)hr);
    }
    if (FAILED(hr) &&
        (request_w != native_w || request_h != native_h)) {
        /* The video processor would not scale: decode native, scale in C. */
        hr = mf_snap_set_output(reader, 0, 0, 0);
    }
    if (FAILED(hr)) {
        status = mf_status(hr);
        goto done;
    }
    if (getenv("WN_MEDIA_LOG") != NULL) {
        int coded_w = 0;
        int coded_h = 0;
        int stride = 0;
        if (mf_snap_current(reader, &coded_w, &coded_h, &stride)) {
            printf("mf: snap native=%dx%d request=%dx%d coded=%dx%d "
                   "stride=%d\n",
                   native_w, native_h, request_w, request_h, coded_w, coded_h,
                   stride);
        }
    }
    if (position_us > 0) {
        PROPVARIANT position;
        int64_t seek_to = position_us;
        if (info.duration_us > 0 && seek_to >= info.duration_us) {
            seek_to = info.duration_us - MF_SNAP_TAIL_US;
            if (seek_to < 0) {
                seek_to = 0;
            }
        }
        memset(&position, 0, sizeof(position));
        position.vt = VT_I8;
        position.hVal.QuadPart = seek_to * 10;
        hr = reader->lpVtbl->SetCurrentPosition(reader, &GUID_NULL, &position);
        if (FAILED(hr)) {
            status = mf_status(hr);
            goto done;
        }
    }
    status = mf_snap_read(reader, position_us, native_w, native_h, max_width,
                          max_height, out_frame);
done:
    reader->lpVtbl->Release(reader);
    mf_leave(&rt);
    return status;
}

wn_media_status wn_media_mf_snapshot_file(const char *path_utf8,
                                          int64_t position_us,
                                          int32_t max_width,
                                          int32_t max_height,
                                          wn_video_frame *out_frame)
{
    wn_media_status status;
    int hardware;

    if (out_frame == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (path_utf8 == NULL || path_utf8[0] == '\0' ||
        strstr(path_utf8, "://") != NULL) {
        return WN_MEDIA_IO;
    }
    hardware = mf_software_forced() ? 0 : 1;
    status = mf_snap_run(path_utf8, hardware, position_us, max_width,
                         max_height, out_frame);
    if (status != WN_MEDIA_OK && status != WN_MEDIA_OOM && hardware) {
        /* Per-call software fallback: a driver that cannot open or decode for
         * a snapshot must not disable real-file thumbnails for this process. */
        InterlockedIncrement(&g_mf_fallbacks);
        status = mf_snap_run(path_utf8, 0, position_us, max_width, max_height,
                             out_frame);
    }
    return status;
}

/* ---------------------------------------------------------------- open */

/* Builds one reader for the requested path. On success the session owns MF and
 * COM for this thread and the reader. */
static wn_media_status mf_open_reader(const wn_media_open_desc *desc,
                                      int hardware, MfSession **out,
                                      int *out_status)
{
    MfSession *state;
    MfRuntime rt;
    HRESULT hr;
    wn_media_status status;

    *out_status = 0;
    state = (MfSession *)calloc(1, sizeof(*state));
    if (state == NULL) {
        return WN_MEDIA_OOM;
    }
    if (!mf_enter(&rt)) {
        free(state);
        return WN_MEDIA_INTERNAL;
    }
    state->com_owned = rt.com_owned;
    state->mf_started = rt.mf_started;
    state->hardware = hardware;
    state->info.struct_size = (uint32_t)sizeof(state->info);
    state->info.video.struct_size = (uint32_t)sizeof(state->info.video);
    state->info.audio.struct_size = (uint32_t)sizeof(state->info.audio);

    state->path = mf_wide_path(desc->path_utf8);
    if (state->path == NULL) {
        status = WN_MEDIA_IO;
        goto fail;
    }
    hr = mf_create_reader(state->path, hardware, &state->reader);
    if (FAILED(hr) || state->reader == NULL) {
        status = mf_status(hr);
        goto fail;
    }
    hr = mf_select_video(state->reader);
    if (FAILED(hr)) {
        status = mf_status(hr);
        goto fail;
    }
    status = mf_read_info(state->reader, desc->path_utf8, &state->info);
    if (status != WN_MEDIA_OK) {
        goto fail;
    }
    state->width = state->info.video.width;
    state->height = state->info.video.height;
    state->coded_width = state->width;
    state->coded_height = state->height;
    state->stride = state->width * 4;
    hr = mf_set_bgra_output(state);
    if (FAILED(hr)) {
        status = mf_status(hr);
        goto fail;
    }
    mf_refresh_current(state);
    state->pool = mf_pool_create((size_t)state->width * (size_t)state->height *
                                 4u);
    if (state->pool == NULL) {
        status = WN_MEDIA_OOM;
        goto fail;
    }
    *out = state;
    return WN_MEDIA_OK;

fail:
    if (state->reader != NULL) {
        state->reader->lpVtbl->Release(state->reader);
    }
    if (state->mf_started) {
        MFShutdown();
    }
    if (state->com_owned) {
        CoUninitialize();
    }
    free(state->path);
    free(state);
    return status;
}

static wn_media_status mf_open(void *context, const wn_media_open_desc *desc,
                               wn_media_session **out_session)
{
    MfSession *state = NULL;
    wn_media_status status;
    int status_code = 0;
    int hardware;
    (void)context;

    if (desc == NULL || desc->path_utf8 == NULL || out_session == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (desc->allowed_formats != 0 &&
        (desc->allowed_formats &
         (WN_MEDIA_BIT(WN_PIXEL_RGBA8) | WN_MEDIA_BIT(WN_PIXEL_BGRA8))) == 0) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    hardware = mf_software_forced() ? 0 : 1;
    status = mf_open_reader(desc, hardware, &state, &status_code);
    if (status != WN_MEDIA_OK && hardware) {
        /* Per-session software fallback: a driver that cannot do DXVA must not
         * disable the file for the whole process. mf_open_reader already
         * released its partial state on failure. */
        InterlockedIncrement(&g_mf_fallbacks);
        state = NULL;
        status = mf_open_reader(desc, 0, &state, &status_code);
        hardware = 0;
    }
    if (status != WN_MEDIA_OK) {
        return status;
    }
    InterlockedExchange(&g_mf_hardware_active, hardware ? 1 : 0);
    wn_media_diag_set_hardware(hardware);
    *out_session = (wn_media_session *)state;
    return WN_MEDIA_OK;
}

/* ------------------------------------------------------------- streams */

static wn_media_status mf_streams(void *context, wn_media_session *session,
                                  wn_media_stream_info *out, uint32_t capacity,
                                  uint32_t *out_count)
{
    MfSession *state = (MfSession *)session;
    (void)context;
    if (state == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (out_count != NULL) {
        *out_count = capacity > 0 ? 1u : 0u;
    }
    if (out != NULL && capacity > 0) {
        out[0] = state->info.video;
        out[0].struct_size = (uint32_t)sizeof(out[0]);
    }
    return WN_MEDIA_OK;
}

/* ------------------------------------------------------------ read path */

static void mf_release_decoded(MfSession *state)
{
    if (state->decoded != NULL) {
        mf_pool_release(state->pool, state->decoded);
        state->decoded = NULL;
    }
}

static void mf_drop_pending(MfSession *state)
{
    if (state->sample != NULL) {
        state->sample->lpVtbl->Release(state->sample);
        state->sample = NULL;
    }
    mf_release_decoded(state);
}

/* Rebuilds the reader in software mode and resumes at the current position.
 * Only used before the first decoded frame, so position 0 is enough. */
static int mf_fallback_software(MfSession *state)
{
    IMFSourceReader *reader = NULL;
    HRESULT hr;
    if (!state->hardware || state->fallbacks > 0) {
        return 0;
    }
    state->fallbacks += 1;
    mf_drop_pending(state);
    if (state->reader != NULL) {
        state->reader->lpVtbl->Release(state->reader);
        state->reader = NULL;
    }
    hr = mf_create_reader(state->path, 0, &reader);
    if (FAILED(hr) || reader == NULL) {
        return 0;
    }
    if (FAILED(mf_select_video(reader))) {
        reader->lpVtbl->Release(reader);
        return 0;
    }
    state->reader = reader;
    if (FAILED(mf_set_bgra_output(state))) {
        return 0;
    }
    mf_refresh_current(state);
    state->eos = 0;
    state->hardware = 0;
    InterlockedIncrement(&g_mf_fallbacks);
    InterlockedExchange(&g_mf_hardware_active, 0);
    wn_media_diag_set_hardware(0);
    return 1;
}

static wn_media_status mf_read(void *context, wn_media_session *session,
                               wn_media_packet *out)
{
    MfSession *state = (MfSession *)session;
    int guard;
    (void)context;
    if (state == NULL || out == NULL || state->reader == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (state->eos) {
        return WN_MEDIA_EOF;
    }
    for (guard = 0; guard < 8; ++guard) {
        IMFSample *sample = NULL;
        DWORD actual = 0;
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        LONGLONG sample_duration = 0;
        double t0 = wn_now_ms();
        HRESULT hr = state->reader->lpVtbl->ReadSample(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
            &actual, &flags, &timestamp, &sample);
        {
            double read_ms = wn_now_ms() - t0;
            LONG x1000 = (LONG)(read_ms * 1000.0);
            InterlockedExchange(&g_mf_read_ms_x1000, x1000);
            InterlockedIncrement(&g_mf_read_count);
            if (x1000 > g_mf_read_worst_x1000) {
                InterlockedExchange(&g_mf_read_worst_x1000, x1000);
            }
        }
        if (FAILED(hr)) {
            if (sample != NULL) {
                sample->lpVtbl->Release(sample);
            }
            /* A hardware decoder that fails before producing anything gets one
             * software retry inside the same session. */
            if (state->frames_read == 0 && mf_fallback_software(state)) {
                continue;
            }
            return mf_status(hr);
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
            if (sample != NULL) {
                sample->lpVtbl->Release(sample);
            }
            state->eos = 1;
            return WN_MEDIA_EOF;
        }
        if ((flags & MF_SOURCE_READERF_ERROR) != 0) {
            if (sample != NULL) {
                sample->lpVtbl->Release(sample);
            }
            if (state->frames_read == 0 && mf_fallback_software(state)) {
                continue;
            }
            return WN_MEDIA_CORRUPT;
        }
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
            mf_refresh_current(state);
        }
        if (sample == NULL) {
            continue; /* stream tick or an ignored stream */
        }
        memset(out, 0, sizeof(*out));
        out->struct_size = (uint32_t)sizeof(*out);
        out->stream = 0;
        out->type = WN_STREAM_VIDEO;
        out->flags = 0;
        out->pts_us = (int64_t)(timestamp / 10);
        if (SUCCEEDED(sample->lpVtbl->GetSampleDuration(sample,
                                                        &sample_duration)) &&
            sample_duration > 0) {
            out->duration_us = (int64_t)(sample_duration / 10);
        }
        out->token = (void *)state;
        state->sample = sample;
        state->pts_us = out->pts_us;
        state->duration_us = out->duration_us;
        state->last_read_pts_us = out->pts_us;
        state->frames_read += 1;
        return WN_MEDIA_OK;
    }
    return WN_MEDIA_AGAIN;
}

/* Copies one RGB32/BGRA sample into a pooled top-down BGRA buffer. No channel
 * swap: MF's 32-bit RGB order in memory is already B,G,R,A. */
static int mf_convert(MfSession *state, unsigned char *dst)
{
    IMFMediaBuffer *buffer = NULL;
    BYTE *data = NULL;
    DWORD length = 0;
    int width = state->width;
    int height = state->height;
    int coded_h = state->coded_height > 0 ? state->coded_height : height;
    int row = width * 4;
    int stride = state->stride;
    int abs_stride;
    int y;
    HRESULT hr;
    int release_buffer = 0;

    if (state->sample == NULL || dst == NULL || width <= 0 || height <= 0) {
        return 0;
    }
    /* One-buffer samples are common: avoid ConvertToContiguousBuffer's copy. */
    {
        DWORD count = 0;
        if (SUCCEEDED(state->sample->lpVtbl->GetBufferCount(state->sample,
                                                            &count)) &&
            count == 1) {
            hr = state->sample->lpVtbl->GetBufferByIndex(state->sample, 0,
                                                         &buffer);
            if (SUCCEEDED(hr) && buffer != NULL) {
                release_buffer = 1;
            } else {
                buffer = NULL;
            }
        }
        if (buffer == NULL) {
            hr = state->sample->lpVtbl->ConvertToContiguousBuffer(
                state->sample, &buffer);
            release_buffer = 1;
        }
    }
    if (buffer == NULL) {
        return 0;
    }
    hr = buffer->lpVtbl->Lock(buffer, &data, NULL, &length);
    if (FAILED(hr) || data == NULL) {
        if (release_buffer) {
            buffer->lpVtbl->Release(buffer);
        }
        return 0;
    }
    abs_stride = stride < 0 ? -stride : stride;
    if (abs_stride < row || (DWORD)(abs_stride * coded_h) > length) {
        abs_stride = row;
        stride = row;
        coded_h = height;
        if ((DWORD)(row * height) > length) {
            buffer->lpVtbl->Unlock(buffer);
            if (release_buffer) {
                buffer->lpVtbl->Release(buffer);
            }
            return 0;
        }
    }
    for (y = 0; y < height; ++y) {
        /* Positive stride: top-down. Negative: bottom-up, with the aligned
         * padding rows at the start of memory. Either way the display crop is
         * the first `height` rows of the picture. */
        const unsigned char *src = stride < 0
                                       ? data + (size_t)(coded_h - 1 - y) *
                                                    (size_t)abs_stride
                                       : data + (size_t)y * (size_t)abs_stride;
        memcpy(dst + (size_t)y * (size_t)row, src, (size_t)row);
    }
    buffer->lpVtbl->Unlock(buffer);
    if (release_buffer) {
        buffer->lpVtbl->Release(buffer);
    }
    return 1;
}

static wn_media_status mf_decode(void *context, wn_media_session *session,
                                 const wn_media_packet *packet)
{
    MfSession *state = (MfSession *)session;
    size_t bytes;
    (void)context;
    (void)packet;
    if (state == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (state->sample == NULL) {
        return WN_MEDIA_AGAIN;
    }
    bytes = (size_t)state->width * (size_t)state->height * 4u;
    /* Return any pending decoded buffer to its CURRENT pool before swapping the
     * pool on a resolution change, otherwise it would be released into the new
     * pool (not found) and freed while the old pool still owns it. */
    mf_release_decoded(state);
    if (state->pool == NULL || state->pool->bytes != bytes) {
        MfPool *pool = mf_pool_create(bytes);
        if (pool == NULL) {
            return WN_MEDIA_OOM;
        }
        mf_pool_unref(state->pool);
        state->pool = pool;
    }
    state->decoded = mf_pool_acquire(state->pool);
    if (state->decoded == NULL) {
        state->sample->lpVtbl->Release(state->sample);
        state->sample = NULL;
        return WN_MEDIA_OOM;
    }
    if (!mf_convert(state, state->decoded)) {
        mf_release_decoded(state);
        state->sample->lpVtbl->Release(state->sample);
        state->sample = NULL;
        return WN_MEDIA_CORRUPT;
    }
    state->sample->lpVtbl->Release(state->sample);
    state->sample = NULL;
    return WN_MEDIA_OK;
}

static void mf_frame_release(void *context, void *object)
{
    mf_pool_release((MfPool *)context, object);
}

static wn_media_status mf_receive_video(void *context,
                                        wn_media_session *session,
                                        wn_video_frame *out)
{
    MfSession *state = (MfSession *)session;
    (void)context;
    if (state == NULL || out == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (state->decoded == NULL) {
        return WN_MEDIA_AGAIN;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->format = WN_PIXEL_BGRA8;
    out->coded_width = state->coded_width > 0 ? state->coded_width
                                              : state->width;
    out->coded_height = state->coded_height > 0 ? state->coded_height
                                                : state->height;
    out->display_width = state->width;
    out->display_height = state->height;
    out->rotation_deg = 0;
    out->planes = 1;
    out->plane[0].data = state->decoded;
    out->plane[0].stride = state->width * 4;
    out->plane[0].width = state->width;
    out->plane[0].height = state->height;
    out->pts_us = state->pts_us;
    out->duration_us = state->duration_us;
    out->flags = 0;
    out->color = WN_MEDIA_COLOR(WN_MATRIX_BT709, WN_RANGE_FULL,
                                WN_PRIMARIES_BT709, WN_TRANSFER_SDR);
    out->native_texture = NULL;
    out->native_kind = WN_NATIVE_NONE;
    out->native_slice = 0;
    out->lease.object = state->decoded;
    out->lease.release = mf_frame_release;
    out->lease.context = state->pool;
    state->decoded = NULL;
    return WN_MEDIA_OK;
}

static wn_media_status mf_receive_audio(void *context,
                                        wn_media_session *session,
                                        wn_audio_frame *out)
{
    (void)context;
    (void)session;
    (void)out;
    return WN_MEDIA_AGAIN; /* E5b */
}

static wn_media_status mf_seek(void *context, wn_media_session *session,
                               int64_t pts_us, uint32_t flags)
{
    MfSession *state = (MfSession *)session;
    PROPVARIANT position;
    HRESULT hr;
    (void)context;
    (void)flags;
    if (state == NULL || state->reader == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (pts_us < 0) {
        pts_us = 0;
    }
    mf_drop_pending(state);
    /* Forward seek inside the current GOP: keep reading instead of jumping
     * back to a keyframe. SetCurrentPosition(5 s) on a file whose only
     * keyframes are 0 and 8.33 s re-decodes 5.7 s; continuing from the current
     * read position decodes only the remaining distance. Semantics are
     * unchanged: the core drops every frame below the target. A backward or
     * very distant seek still repositions. */
    if (getenv("WN_MEDIA_MF_NO_FORWARD") == NULL && state->frames_read > 0 &&
        pts_us >= state->last_read_pts_us &&
        pts_us - state->last_read_pts_us <= 30 * 1000 * 1000) {
        if (getenv("WN_MEDIA_LOG") != NULL) {
            printf("mf: seek forward target=%lld last=%lld frames=%d\n",
                   (long long)pts_us, (long long)state->last_read_pts_us,
                   state->frames_read);
        }
        state->eos = 0;
        return WN_MEDIA_OK;
    }
    if (getenv("WN_MEDIA_LOG") != NULL) {
        printf("mf: seek reposition target=%lld last=%lld frames=%d\n",
               (long long)pts_us, (long long)state->last_read_pts_us,
               state->frames_read);
    }
    /* SetCurrentPosition is keyframe based: the source reader seeks to the
     * closest keyframe at/before the target and decodes forward. The core
     * measures the whole flush+seek+decode-to-target sequence. */
    memset(&position, 0, sizeof(position));
    position.vt = VT_I8;
    position.hVal.QuadPart = pts_us * 10;
    hr = state->reader->lpVtbl->SetCurrentPosition(state->reader, &GUID_NULL,
                                                   &position);
    if (FAILED(hr)) {
        return mf_status(hr);
    }
    state->last_read_pts_us = pts_us;
    state->eos = 0;
    return WN_MEDIA_OK;
}

static wn_media_status mf_flush(void *context, wn_media_session *session)
{
    MfSession *state = (MfSession *)session;
    (void)context;
    if (state == NULL || state->reader == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    /* Only drop the sample we hold. IMFSourceReader::Flush would discard the
     * reader's prefetched window and leave the next read at the END of that
     * window (measured: ~6.1 s after a seek to 0), which breaks the forward
     * seek path. SetCurrentPosition already discards the queue when a seek
     * really needs to reposition. */
    mf_drop_pending(state);
    state->eos = 0;
    return WN_MEDIA_OK;
}

static wn_media_status mf_close(void *context, wn_media_session *session)
{
    MfSession *state = (MfSession *)session;
    (void)context;
    if (state == NULL) {
        return WN_MEDIA_OK;
    }
    mf_drop_pending(state);
    if (state->reader != NULL) {
        state->reader->lpVtbl->Release(state->reader);
        state->reader = NULL;
    }
    mf_pool_unref(state->pool);
    state->pool = NULL;
    if (state->mf_started) {
        MFShutdown();
        state->mf_started = 0;
    }
    if (state->com_owned) {
        CoUninitialize();
        state->com_owned = 0;
    }
    free(state->path);
    free(state);
    return WN_MEDIA_OK;
}

static void mf_destroy(void *context)
{
    (void)context;
}

static const wn_media_provider_ops g_mf_ops = {
    (uint32_t)sizeof(wn_media_provider_ops),
    WN_MEDIA_ABI_VERSION,
    "mf",
    mf_caps,
    mf_probe,
    mf_open,
    mf_streams,
    mf_read,
    mf_seek,
    mf_decode,
    mf_receive_video,
    mf_receive_audio,
    mf_flush,
    mf_close,
    mf_destroy
};

const wn_media_provider_ops *wn_media_mf_ops(void)
{
    return &g_mf_ops;
}

void *wn_media_mf_context(void)
{
    return NULL;
}

int wn_media_mf_available(void)
{
    MfRuntime rt;
    int ok = mf_enter(&rt);
    if (ok) {
        mf_leave(&rt);
    }
    return ok;
}

#endif /* _WIN32 */
