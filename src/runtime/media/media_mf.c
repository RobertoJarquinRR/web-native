/*
 * media_mf.c - Media Foundation H.264/HEVC video provider (E5a, Windows).
 *
 * docs/media-v1.md §7.4: the system decoder is an optional capability, not a
 * link-time dependency of the core. The provider runs every operation on the
 * caller's thread; in product builds that is the per-session media thread, and
 * MFStartup/CoInitializeEx happen there, before the first SourceReader.
 *
 * Pipeline:
 *   MFCreateSourceReaderFromURL -> FIRST_VIDEO_STREAM only -> current media
 *   type MFVideoFormat_RGB32 -> ReadSample -> BGRA buffer converted to the
 *   top-down RGBA8 frame the E4 sink already uploads.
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

typedef struct {
    int com_owned;
    int mf_started;
} MfRuntime;

typedef struct {
    IMFSourceReader *reader;
    wn_media_info info;
    IMFSample *sample;      /* pending sample returned by read() */
    int64_t pts_us;
    int64_t duration_us;
    unsigned char *decoded; /* RGBA8 produced by decode() */
    int width;              /* display width (native, cropped) */
    int height;             /* display height */
    int coded_width;        /* decoder surface width (may be aligned) */
    int coded_height;       /* decoder surface height (may be aligned) */
    int stride;             /* signed: negative means bottom-up */
    int eos;
    int com_owned;
    int mf_started;
} MfSession;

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

/* Creates a source reader with the video processor enabled so the color
 * converter can output RGB32 (docs: MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING). */
static HRESULT mf_create_reader(const wchar_t *path, IMFSourceReader **out)
{
    IMFAttributes *attributes = NULL;
    HRESULT hr = MFCreateAttributes(&attributes, 1);
    if (SUCCEEDED(hr) && attributes != NULL) {
        attributes->lpVtbl->SetUINT32(
            attributes, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        /* E5a produces CPU RGBA8. Keep the decode/convert path off the GPU so
         * a seek cannot stall the D3D11 UI thread on a hardware decoder. */
        attributes->lpVtbl->SetUINT32(attributes,
                                      &MF_SOURCE_READER_DISABLE_DXVA, TRUE);
    }
    hr = MFCreateSourceReaderFromURL(path, attributes, out);
    if (attributes != NULL) {
        attributes->lpVtbl->Release(attributes);
    }
    return hr;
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
    out->pixel_formats = WN_MEDIA_BIT(WN_PIXEL_RGBA8);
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
    hr = mf_create_reader(wide, &reader);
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

/* ---------------------------------------------------------------- open */

static wn_media_status mf_open(void *context, const wn_media_open_desc *desc,
                               wn_media_session **out_session)
{
    MfSession *state;
    IMFMediaType *type = NULL;
    IMFMediaType *current = NULL;
    wchar_t *wide;
    MfRuntime rt;
    HRESULT hr;
    wn_media_status status;
    (void)context;

    if (desc == NULL || desc->path_utf8 == NULL || out_session == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (desc->allowed_formats != 0 &&
        (desc->allowed_formats & WN_MEDIA_BIT(WN_PIXEL_RGBA8)) == 0) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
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
    state->info.struct_size = (uint32_t)sizeof(state->info);
    state->info.video.struct_size = (uint32_t)sizeof(state->info.video);
    state->info.audio.struct_size = (uint32_t)sizeof(state->info.audio);

    wide = mf_wide_path(desc->path_utf8);
    if (wide == NULL) {
        goto io_error;
    }
    hr = mf_create_reader(wide, &state->reader);
    free(wide);
    if (FAILED(hr) || state->reader == NULL) {
        goto mf_error;
    }
    hr = mf_select_video(state->reader);
    if (FAILED(hr)) {
        goto mf_error;
    }
    status = mf_read_info(state->reader, desc->path_utf8, &state->info);
    if (status != WN_MEDIA_OK) {
        goto status_error;
    }

    /* RGB32 is what the E4 RGBA sink consumes; request it before anything. */
    hr = MFCreateMediaType(&type);
    if (FAILED(hr)) {
        goto mf_error;
    }
    type->lpVtbl->SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    hr = state->reader->lpVtbl->SetCurrentMediaType(
        state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type);
    if (FAILED(hr)) {
        /* Some drivers only expose ARGB32 for the color converter. */
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_ARGB32);
        hr = state->reader->lpVtbl->SetCurrentMediaType(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL,
            type);
    }
    type->lpVtbl->Release(type);
    type = NULL;
    if (FAILED(hr)) {
        goto mf_error;
    }
    hr = state->reader->lpVtbl->GetCurrentMediaType(
        state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &current);
    if (FAILED(hr) || current == NULL) {
        goto mf_error;
    }
    current->lpVtbl->Release(current);
    state->width = state->info.video.width;
    state->height = state->info.video.height;
    state->coded_width = state->width;
    state->coded_height = state->height;
    state->stride = state->width * 4;
    mf_refresh_current(state);
    *out_session = (wn_media_session *)state;
    return WN_MEDIA_OK;

io_error:
    status = WN_MEDIA_IO;
    goto status_error;
mf_error:
    status = mf_status(hr);
status_error:
    if (state->reader != NULL) {
        state->reader->lpVtbl->Release(state->reader);
    }
    if (state->mf_started) {
        MFShutdown();
    }
    if (state->com_owned) {
        CoUninitialize();
    }
    free(state);
    return status;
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

static void mf_drop_pending(MfSession *state)
{
    if (state->sample != NULL) {
        state->sample->lpVtbl->Release(state->sample);
        state->sample = NULL;
    }
    free(state->decoded);
    state->decoded = NULL;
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
        HRESULT hr = state->reader->lpVtbl->ReadSample(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
            &actual, &flags, &timestamp, &sample);
        if (FAILED(hr)) {
            if (sample != NULL) {
                sample->lpVtbl->Release(sample);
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
        return WN_MEDIA_OK;
    }
    return WN_MEDIA_AGAIN;
}

/* Converts one RGB32 sample (BGRA, possibly bottom-up) to top-down RGBA8. */
static unsigned char *mf_convert(MfSession *state, int *out_width,
                                 int *out_height)
{
    IMFMediaBuffer *buffer = NULL;
    BYTE *data = NULL;
    DWORD length = 0;
    unsigned char *rgba;
    int width = state->width;
    int height = state->height;
    int coded_h = state->coded_height > 0 ? state->coded_height : height;
    int row = width * 4;
    int stride = state->stride;
    int abs_stride;
    int y;
    HRESULT hr;

    if (state->sample == NULL || width <= 0 || height <= 0) {
        return NULL;
    }
    hr = state->sample->lpVtbl->ConvertToContiguousBuffer(state->sample,
                                                          &buffer);
    if (FAILED(hr) || buffer == NULL) {
        return NULL;
    }
    hr = buffer->lpVtbl->Lock(buffer, &data, NULL, &length);
    if (FAILED(hr) || data == NULL) {
        buffer->lpVtbl->Release(buffer);
        return NULL;
    }
    abs_stride = stride < 0 ? -stride : stride;
    if (abs_stride < row || (DWORD)(abs_stride * coded_h) > length) {
        abs_stride = row;
        stride = row;
        coded_h = height;
        if ((DWORD)(row * height) > length) {
            buffer->lpVtbl->Unlock(buffer);
            buffer->lpVtbl->Release(buffer);
            return NULL;
        }
    }
    rgba = (unsigned char *)malloc((size_t)row * (size_t)height);
    if (rgba == NULL) {
        buffer->lpVtbl->Unlock(buffer);
        buffer->lpVtbl->Release(buffer);
        return NULL;
    }
    for (y = 0; y < height; ++y) {
        /* Positive stride: top-down. Negative: bottom-up, with the aligned
         * padding rows at the start of memory. Either way the display crop is
         * the first `height` rows of the picture. */
        const unsigned char *src = stride < 0
                                       ? data + (size_t)(coded_h - 1 - y) *
                                                    (size_t)abs_stride
                                       : data + (size_t)y * (size_t)abs_stride;
        unsigned char *dst = rgba + (size_t)y * (size_t)row;
        int x;
        for (x = 0; x < width; ++x) {
            dst[x * 4 + 0] = src[x * 4 + 2]; /* B G R A -> R G B A */
            dst[x * 4 + 1] = src[x * 4 + 1];
            dst[x * 4 + 2] = src[x * 4 + 0];
            dst[x * 4 + 3] = 0xFF;
        }
    }
    buffer->lpVtbl->Unlock(buffer);
    buffer->lpVtbl->Release(buffer);
    *out_width = width;
    *out_height = height;
    return rgba;
}

static wn_media_status mf_decode(void *context, wn_media_session *session,
                                 const wn_media_packet *packet)
{
    MfSession *state = (MfSession *)session;
    (void)context;
    (void)packet;
    if (state == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (state->sample == NULL) {
        return WN_MEDIA_AGAIN;
    }
    free(state->decoded);
    state->decoded = mf_convert(state, &state->width, &state->height);
    state->sample->lpVtbl->Release(state->sample);
    state->sample = NULL;
    if (state->decoded == NULL) {
        return WN_MEDIA_CORRUPT;
    }
    return WN_MEDIA_OK;
}

static void mf_frame_release(void *context, void *object)
{
    (void)context;
    free(object);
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
    out->format = WN_PIXEL_RGBA8;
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
    out->lease.context = NULL;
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
    memset(&position, 0, sizeof(position));
    position.vt = VT_I8;
    position.hVal.QuadPart = pts_us * 10;
    hr = state->reader->lpVtbl->SetCurrentPosition(state->reader, &GUID_NULL,
                                                   &position);
    if (FAILED(hr)) {
        return mf_status(hr);
    }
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
    mf_drop_pending(state);
    (void)state->reader->lpVtbl->Flush(
        state->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS);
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
    if (state->mf_started) {
        MFShutdown();
        state->mf_started = 0;
    }
    if (state->com_owned) {
        CoUninitialize();
        state->com_owned = 0;
    }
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
