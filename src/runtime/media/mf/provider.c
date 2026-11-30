/*
 * provider.c - Media Foundation provider registration, lifecycle and metadata.
 *
 * Private to media/mf: the provider vtable, the process diagnostics counters,
 * COM/MF startup, the SourceReader open/close lifecycle and the stream info
 * read from the native type. No Media Foundation type or helper crosses
 * media_mf.h; mf_internal.h is the seam shared with the other units.
 */
#include "media/media_mf.h"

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

int wn_media_mf_output_format(void)
{
    return WN_PIXEL_NONE;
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

#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>

#include "mf_internal.h"

volatile LONG g_mf_hardware_active = 0;
volatile LONG g_mf_fallbacks = 0;
volatile LONG g_mf_pool_allocs = 0;
volatile LONG g_mf_pool_reuses = 0;
volatile LONG g_mf_read_count = 0;
volatile LONG g_mf_read_ms_x1000 = 0;
volatile LONG g_mf_read_worst_x1000 = 0;
volatile LONG g_mf_snap_created = 0;
volatile LONG g_mf_snap_released = 0;
volatile LONG g_mf_output_format = WN_PIXEL_NONE;
/* GUID_NULL is not guaranteed to be visible when initguid.h changes the
 * DEFINE_GUID mode; a local zero GUID has the same semantics. */
const GUID mf_guid_null = { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } };

int wn_media_mf_output_format(void)
{
    return (int)g_mf_output_format;
}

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

/* ------------------------------------------------------------- runtime */

int mf_enter(MfRuntime *rt)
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

void mf_leave(MfRuntime *rt)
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

wn_media_status mf_status(HRESULT hr)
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

wchar_t *mf_wide_path(const char *path)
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

/* ------------------------------------------------------------ metadata */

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
void mf_frame_size(IMFMediaType *type, UINT32 *width, UINT32 *height)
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

int mf_software_forced(void)
{
    const char *value = getenv("WN_MEDIA_MF_SOFTWARE");
    return value != NULL && value[0] != '\0' && strcmp(value, "0") != 0;
}

/* Reads the container color metadata; absent values fall back to BT.709
 * limited for HD and BT.601 limited for SD (docs/media-v1.md §4.5). */
static uint32_t mf_color_from_type(IMFMediaType *type, int height)
{
    UINT32 value = 0;
    uint32_t matrix = height >= 720 ? WN_MATRIX_BT709 : WN_MATRIX_BT601;
    uint32_t range = WN_RANGE_LIMITED;
    uint32_t primaries = WN_PRIMARIES_BT709;
    uint32_t transfer = WN_TRANSFER_SDR;

    if (type == NULL) {
        return WN_MEDIA_COLOR(matrix, range, primaries, transfer);
    }
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_YUV_MATRIX, &value))) {
        if (value == (UINT32)MFVideoTransferMatrix_BT601) {
            matrix = WN_MATRIX_BT601;
        } else if (value == (UINT32)MFVideoTransferMatrix_BT2020_10 ||
                   value == (UINT32)MFVideoTransferMatrix_BT2020_12) {
            matrix = WN_MATRIX_BT2020_NCL;
        } else if (value == (UINT32)MFVideoTransferMatrix_BT709) {
            matrix = WN_MATRIX_BT709;
        }
    }
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE,
                                          &value))) {
        /* MF's names are inverted: Normal/0_255 = 1 is full range,
         * Wide/16_235 = 2 is limited. */
        if (value == (UINT32)MFNominalRange_0_255 ||
            value == (UINT32)MFNominalRange_Normal) {
            range = WN_RANGE_FULL;
        }
    }
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_VIDEO_PRIMARIES,
                                          &value))) {
        if (value == (UINT32)MFVideoPrimaries_BT2020) {
            primaries = WN_PRIMARIES_BT2020;
        } else if (value == (UINT32)MFVideoPrimaries_Display_P3) {
            primaries = WN_PRIMARIES_DISPLAY_P3;
        }
    }
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_TRANSFER_FUNCTION,
                                          &value))) {
        if (value == (UINT32)MFVideoTransFunc_2084) {
            transfer = WN_TRANSFER_PQ;
        } else if (value == (UINT32)MFVideoTransFunc_HLG) {
            transfer = WN_TRANSFER_HLG;
        }
    }
    return WN_MEDIA_COLOR(matrix, range, primaries, transfer);
}

static uint32_t mf_rotation_from_type(IMFMediaType *type)
{
    UINT32 value = 0;
    if (type != NULL &&
        SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_VIDEO_ROTATION,
                                         &value))) {
        if (value == (UINT32)MFVideoRotationFormat_90) {
            return 90;
        }
        if (value == (UINT32)MFVideoRotationFormat_180) {
            return 180;
        }
        if (value == (UINT32)MFVideoRotationFormat_270) {
            return 270;
        }
    }
    return 0;
}

/* 10-bit sources get P010 when the sink supports it. MPEG-2/HEVC profile
 * numbers are the only bit-depth signal SourceReader exposes reliably. */
static int mf_profile_is_10bit(IMFMediaType *type, uint32_t codec)
{
    UINT32 profile = 0;
    if (type == NULL ||
        FAILED(type->lpVtbl->GetUINT32(type, &MF_MT_MPEG2_PROFILE, &profile))) {
        return 0;
    }
    if (codec == WN_CODEC_H264) {
        return profile == 110 || profile == 122 || profile == 244;
    }
    if (codec == WN_CODEC_HEVC) {
        return profile == 2; /* Main10 */
    }
    return 0;
}

/* Fills container/duration/stream info from the native video type. */
wn_media_status mf_read_info(IMFSourceReader *reader, const char *path,
                             wn_media_info *out, int *out_bit10)
{
    IMFMediaType *native = NULL;
    PROPVARIANT duration;
    HRESULT hr;
    GUID subtype;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 codec = WN_CODEC_UNKNOWN;
    uint32_t rotation = 0;
    uint32_t color = 0;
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
    codec = mf_codec_from_guid(&subtype);
    rotation = mf_rotation_from_type(native);
    color = mf_color_from_type(native, (int)height);
    if (getenv("WN_MEDIA_LOG") != NULL) {
        UINT32 attr = 0;
        HRESULT rh = native->lpVtbl->GetUINT32(
            native, &MF_MT_VIDEO_ROTATION, &attr);
        printf("mf: native rotation hr=0x%08lx value=%u color=0x%08x\n",
               (unsigned long)rh, (unsigned)attr,
               (unsigned)mf_color_from_type(native, (int)height));
    }
    if (out_bit10 != NULL) {
        *out_bit10 = mf_profile_is_10bit(native, codec);
    }
    native->lpVtbl->Release(native);
    if (width == 0 || height == 0) {
        return WN_MEDIA_UNSUPPORTED_CODEC;
    }
    out->flags = WN_MEDIA_INFO_SEEKABLE;
    out->stream_count = 1;
    out->duration_us = duration_us;
    out->video.type = WN_STREAM_VIDEO;
    out->video.codec = codec;
    out->video.index = 0;
    out->video.duration_us = duration_us;
    out->video.width = (int32_t)width;
    out->video.height = (int32_t)height;
    out->video.display_width =
        (rotation == 90 || rotation == 270) ? (int32_t)height : (int32_t)width;
    out->video.display_height =
        (rotation == 90 || rotation == 270) ? (int32_t)width : (int32_t)height;
    out->video.rotation_deg = rotation;
    out->video.color = color;
    /* E5b: the audio stream is metadata only at probe time; the session opens
     * a sink only when this says WN_STREAM_AUDIO. */
    mf_read_audio_info(reader, out);
    return WN_MEDIA_OK;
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
    out->flags = WN_MEDIA_CAP_ASYNC | WN_MEDIA_CAP_SEEK |
                 WN_MEDIA_CAP_HW_DECODE | WN_MEDIA_CAP_AUDIO;
    out->containers = WN_MEDIA_BIT(WN_CONTAINER_MP4) |
                      WN_MEDIA_BIT(WN_CONTAINER_MKV) |
                      WN_MEDIA_BIT(WN_CONTAINER_AVI);
    out->video_codecs = WN_MEDIA_BIT(WN_CODEC_H264) |
                        WN_MEDIA_BIT(WN_CODEC_HEVC);
    out->audio_codecs = WN_MEDIA_BIT(WN_CODEC_AAC) |
                        WN_MEDIA_BIT(WN_CODEC_MP3) |
                        WN_MEDIA_BIT(WN_CODEC_FLAC) |
                        WN_MEDIA_BIT(WN_CODEC_VORBIS);
    out->pixel_formats = WN_MEDIA_BIT(WN_PIXEL_RGBA8) |
                         WN_MEDIA_BIT(WN_PIXEL_BGRA8) |
                         WN_MEDIA_BIT(WN_PIXEL_NV12) |
                         WN_MEDIA_BIT(WN_PIXEL_P010) |
                         WN_MEDIA_BIT(WN_PIXEL_NATIVE);
    out->max_video_width = 4096;
    out->max_video_height = 4096;
    out->max_audio_channels = 8;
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
    status = mf_read_info(reader, path_utf8, out, NULL);
    reader->lpVtbl->Release(reader);
    mf_leave(&rt);
    return status;
}

/* ---------------------------------------------------------------- open */

/* Builds one reader for the requested path. On success the session owns MF,
 * COM and the reader for this thread. */
static wn_media_status mf_open_reader(const wn_media_open_desc *desc,
                                      int hardware, MfSession **out,
                                      int *out_status)
{
    MfSession *state;
    MfRuntime rt;
    HRESULT hr;
    wn_media_status status;
    int bit10 = 0;
    int allowed;
    MfOutput want = MF_OUT_BGRA;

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
    state->output = MF_OUT_BGRA;
    state->info.struct_size = (uint32_t)sizeof(state->info);
    state->info.video.struct_size = (uint32_t)sizeof(state->info.video);
    state->info.audio.struct_size = (uint32_t)sizeof(state->info.audio);

    if (desc->allowed_formats != 0 &&
        (desc->allowed_formats &
         (WN_MEDIA_BIT(WN_PIXEL_RGBA8) | WN_MEDIA_BIT(WN_PIXEL_BGRA8) |
          WN_MEDIA_BIT(WN_PIXEL_NV12) | WN_MEDIA_BIT(WN_PIXEL_P010) |
          WN_MEDIA_BIT(WN_PIXEL_NATIVE))) == 0) {
        status = WN_MEDIA_UNSUPPORTED_CODEC;
        goto fail;
    }

    /* Hardware decode needs a device manager built on the renderer's device.
     * Failure is not fatal: the session continues with software NV12. */
    if (hardware && desc->native_kind == WN_NATIVE_D3D11 &&
        desc->native_device != NULL) {
        hr = MFCreateDXGIDeviceManager(&state->dxgi_token,
                                       &state->dxgi_manager);
        if (SUCCEEDED(hr) && state->dxgi_manager != NULL) {
            hr = state->dxgi_manager->lpVtbl->ResetDevice(
                state->dxgi_manager, (IUnknown *)desc->native_device,
                state->dxgi_token);
        }
        if (FAILED(hr) || state->dxgi_manager == NULL) {
            if (state->dxgi_manager != NULL) {
                state->dxgi_manager->lpVtbl->Release(state->dxgi_manager);
                state->dxgi_manager = NULL;
            }
            hardware = 0;
            InterlockedIncrement(&g_mf_fallbacks);
        }
    } else {
        hardware = 0;
    }
    state->hardware = hardware;

    state->path = mf_wide_path(desc->path_utf8);
    if (state->path == NULL) {
        status = WN_MEDIA_IO;
        goto fail;
    }
    /* Advanced video processing is the modern video processor path; some
     * builds reject it, so legacy video processing is the fallback. */
    hr = mf_create_reader_ex(state->path, hardware, 1, state->dxgi_manager,
                             &state->reader);
    if (FAILED(hr) || state->reader == NULL) {
        if (getenv("WN_MEDIA_LOG") != NULL) {
            printf("mf: advanced reader rejected hr=0x%08lx\n",
                   (unsigned long)hr);
        }
        hr = mf_create_reader_ex(state->path, hardware, 0, state->dxgi_manager,
                                 &state->reader);
    }
    if (FAILED(hr) || state->reader == NULL) {
        status = mf_status(hr);
        goto fail;
    }
    {
        int want_audio = (desc->flags & WN_MEDIA_OPEN_AUDIO_OFF) == 0;
        hr = mf_select_streams(state->reader, 1, want_audio);
        if (FAILED(hr)) {
            status = mf_status(hr);
            goto fail;
        }
    }
    status = mf_read_info(state->reader, desc->path_utf8, &state->info, &bit10);
    if (status != WN_MEDIA_OK) {
        goto fail;
    }
    /* E5b: audio is optional. A file without an audio track, or a decoder
     * that cannot produce PCM/float, keeps video playing silently. */
    if ((desc->flags & WN_MEDIA_OPEN_AUDIO_OFF) == 0 &&
        state->info.audio.type == WN_STREAM_AUDIO) {
        if (FAILED(mf_set_audio_output(state))) {
            state->audio_enabled = 0;
        }
    }
    state->width = state->info.video.width;
    state->height = state->info.video.height;
    state->coded_width = state->width;
    state->coded_height = state->height;
    state->stride = mf_row_bytes(MF_OUT_BGRA, state->width);
    state->rotation = (int)state->info.video.rotation_deg;

    allowed = (int)desc->allowed_formats;
    if (allowed == 0 || (allowed & (WN_MEDIA_BIT(WN_PIXEL_NV12) |
                                    WN_MEDIA_BIT(WN_PIXEL_P010))) != 0) {
        if (bit10 && (allowed == 0 ||
                      (allowed & WN_MEDIA_BIT(WN_PIXEL_P010)) != 0)) {
            want = MF_OUT_P010;
        } else if (allowed == 0 ||
                   (allowed & WN_MEDIA_BIT(WN_PIXEL_NV12)) != 0) {
            want = MF_OUT_NV12;
        } else {
            /* P010-only sink: let the video processor upconvert 8-bit. */
            want = MF_OUT_P010;
        }
        if (allowed != 0 &&
            (allowed & WN_MEDIA_BIT(want == MF_OUT_P010 ? WN_PIXEL_P010
                                                        : WN_PIXEL_NV12)) == 0) {
            want = MF_OUT_BGRA;
        }
    }
    hr = mf_set_video_output(state, want);
    if (FAILED(hr)) {
        status = mf_status(hr);
        goto fail;
    }
    mf_refresh_current(state);
    state->pool = mf_pool_create(mf_frame_bytes(state));
    if (state->pool == NULL) {
        status = WN_MEDIA_OOM;
        goto fail;
    }
    if (getenv("WN_MEDIA_LOG") != NULL) {
        printf("mf: open %dx%d output=%d bit10=%d hardware=%d dxgi=%d "
               "audio=%d/%d Hz/%d ch\n",
               state->width, state->height, state->output, state->bit10,
               state->hardware, state->dxgi_manager != NULL,
               state->audio_enabled, state->audio_rate, state->audio_channels);
    }
    *out = state;
    return WN_MEDIA_OK;

fail:
    if (state->reader != NULL) {
        state->reader->lpVtbl->Release(state->reader);
    }
    if (state->dxgi_manager != NULL) {
        state->dxgi_manager->lpVtbl->Release(state->dxgi_manager);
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
    /* DXVA is only attempted when the renderer exposed its D3D11 device. */
    hardware = !mf_software_forced() &&
                       desc->native_kind == WN_NATIVE_D3D11 &&
                       desc->native_device != NULL
                   ? 1
                   : 0;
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
    hardware = state->hardware;
    InterlockedExchange(&g_mf_hardware_active, hardware ? 1 : 0);
    InterlockedExchange(&g_mf_output_format, (LONG)state->output);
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
    if (state->dxgi_manager != NULL) {
        state->dxgi_manager->lpVtbl->Release(state->dxgi_manager);
        state->dxgi_manager = NULL;
    }
    mf_pool_unref(state->pool);
    state->pool = NULL;
    mf_pool_unref(state->audio_pool);
    state->audio_pool = NULL;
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
