/*
 * snapshot.c - one-shot frame extraction (wn_media_mf_snapshot_file).
 *
 * Private to media/mf: opens a temporary SourceReader on the calling thread,
 * seeks and decodes the first frame at/after the target, scales it inside the
 * requested box, and returns a BGRA8 frame whose lease owns its buffer. No
 * session, worker or pool is involved and the provider vtable does not change.
 */
#include "media/media_mf.h"

#if !defined(_WIN32)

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

#include "mf_internal.h"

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
 * same memory layout and the only fallback, as in mf_try_output. */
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
    hr = mf_create_reader_ex(wide, hardware, 1, NULL, &reader);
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
    status = mf_read_info(reader, path_utf8, &info, NULL);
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
        hr = reader->lpVtbl->SetCurrentPosition(reader, &mf_guid_null, &position);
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

#endif /* _WIN32 */
