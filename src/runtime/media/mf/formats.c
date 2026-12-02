/*
 * formats.c - output negotiation, stride handling and frame conversion.
 *
 * Private to media/mf: picks the decoder output (NV12/P010/BGRA), reads the
 * current type's geometry and stride, packs a decoded sample into a pooled
 * buffer, and imports D3D11VA surfaces without a CPU copy. No Media
 * Foundation type or helper crosses media_mf.h.
 */
#include "mf_internal.h"

/* ----------------------------------------------------------- format size */

int mf_is_yuv(int output)
{
    return output == MF_OUT_NV12 || output == MF_OUT_P010;
}

/* Bytes per row for the visible picture (packed, no decoder padding). */
int mf_row_bytes(int output, int width)
{
    if (output == MF_OUT_BGRA) {
        return width * 4;
    }
    return output == MF_OUT_P010 ? width * 2 : width;
}

static int mf_uv_row_bytes(int output, int width)
{
    int chroma_w = (width + 1) / 2;
    return output == MF_OUT_P010 ? chroma_w * 4 : chroma_w * 2;
}

/* Bytes of one packed decoded frame; the pool is sized with this. */
size_t mf_frame_bytes(const MfSession *state)
{
    int row = mf_row_bytes(state->output, state->width);
    if (!mf_is_yuv(state->output)) {
        return (size_t)row * (size_t)state->height;
    }
    return (size_t)row * (size_t)state->height +
           (size_t)mf_uv_row_bytes(state->output, state->width) *
               (size_t)((state->height + 1) / 2);
}

/* ----------------------------------------------------------- negotiation */

/* Refreshes the current-type geometry after a type change. The visible size
 * stays the container's native size; the current type only tells us the
 * decoder buffer's pitch (and, for import, its aligned height). */
void mf_refresh_current(MfSession *state)
{
    IMFMediaType *current = NULL;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 stride = 0;
    int row;

    if (FAILED(state->reader->lpVtbl->GetCurrentMediaType(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
            &current)) ||
        current == NULL) {
        return;
    }
    mf_frame_size(current, &width, &height);
    if (getenv("WN_MEDIA_LOG") != NULL) {
        UINT32 attr = 0;
        HRESULT rh = current->lpVtbl->GetUINT32(
            current, &MF_MT_VIDEO_ROTATION, &attr);
        printf("mf: current rotation hr=0x%08lx value=%u\n",
               (unsigned long)rh, (unsigned)attr);
    }
    if (width > 0 && height > 0) {
        state->coded_width = (int)width;
        state->coded_height = (int)height;
    }
    if (state->info.video.width > 0 && state->info.video.height > 0) {
        state->width = (int)state->info.video.width;
        state->height = (int)state->info.video.height;
    } else if (state->width <= 0) {
        state->width = state->coded_width;
        state->height = state->coded_height;
    }
    row = mf_row_bytes(state->output, state->width);
    if (SUCCEEDED(current->lpVtbl->GetUINT32(current, &MF_MT_DEFAULT_STRIDE,
                                             &stride)) &&
        (int32_t)stride != 0) {
        state->stride = (int32_t)stride;
    } else {
        state->stride = row;
    }
    if (state->stride < 0) {
        state->stride = -state->stride;
    }
    if (state->stride < row) {
        state->stride = row;
    }
    state->uv_stride = mf_is_yuv(state->output)
                           ? (state->stride > mf_uv_row_bytes(state->output,
                                                              state->width)
                                  ? state->stride
                                  : mf_uv_row_bytes(state->output,
                                                    state->width))
                           : 0;
    current->lpVtbl->Release(current);
}

/* Negotiates one output format. RGB32/ARGB32 is the fallback when the video
 * processor refuses NV12/P010 (or the sink cannot consume YUV). */
static HRESULT mf_try_output(IMFSourceReader *reader, MfOutput output)
{
    IMFMediaType *type = NULL;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr) || type == NULL) {
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }
    type->lpVtbl->SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    if (output == MF_OUT_NV12) {
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
    } else if (output == MF_OUT_P010) {
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_P010);
    } else {
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    }
    hr = reader->lpVtbl->SetCurrentMediaType(
        reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type);
    if (FAILED(hr) && output == MF_OUT_BGRA) {
        type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, &MFVideoFormat_ARGB32);
        hr = reader->lpVtbl->SetCurrentMediaType(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, type);
    }
    type->lpVtbl->Release(type);
    return hr;
}

/* Tries the preferred format, then the lower-bandwidth 8-bit path, then
 * RGB32. The chosen format is stored on the session. */
HRESULT mf_set_video_output(MfSession *state, MfOutput want)
{
    MfOutput order[3];
    int count = 0;
    int i;
    HRESULT hr = E_FAIL;

    if (want == MF_OUT_P010) {
        order[count++] = MF_OUT_P010;
        order[count++] = MF_OUT_NV12;
        order[count++] = MF_OUT_BGRA;
    } else if (want == MF_OUT_NV12) {
        order[count++] = MF_OUT_NV12;
        order[count++] = MF_OUT_BGRA;
    } else {
        order[count++] = MF_OUT_BGRA;
    }
    for (i = 0; i < count; ++i) {
        hr = mf_try_output(state->reader, order[i]);
        if (SUCCEEDED(hr)) {
            state->output = order[i];
            state->bit10 = order[i] == MF_OUT_P010;
            return hr;
        }
        if (getenv("WN_MEDIA_LOG") != NULL) {
            printf("mf: output %d rejected hr=0x%08lx\n", (int)order[i],
                   (unsigned long)hr);
        }
    }
    return hr;
}

/* ------------------------------------------------------------ conversion */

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
         * the first height rows of the picture. */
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

/* Copies a software NV12/P010 sample into a packed two-plane buffer. The UV
 * plane may start after the decoder's aligned luma height; the buffer length
 * is the authority when the current type reports the visible height. */
static int mf_convert_yuv(MfSession *state, IMFMediaBuffer *buffer,
                          unsigned char *dst)
{
    BYTE *data = NULL;
    DWORD length = 0;
    int y_row = mf_row_bytes(state->output, state->width);
    int uv_row = mf_uv_row_bytes(state->output, state->width);
    int uv_h = (state->height + 1) / 2;
    int stride;
    int uv_stride;
    int coded_h;
    size_t uv_offset;
    int y;
    HRESULT hr;

    if (buffer == NULL || dst == NULL || state->width <= 0 ||
        state->height <= 0) {
        return 0;
    }
    hr = buffer->lpVtbl->Lock(buffer, &data, NULL, &length);
    if (FAILED(hr) || data == NULL) {
        return 0;
    }
    stride = state->stride > 0 ? state->stride : y_row;
    uv_stride = state->uv_stride > 0 ? state->uv_stride : uv_row;
    coded_h = state->coded_height > 0 ? state->coded_height : state->height;
    uv_offset = (size_t)stride * (size_t)coded_h;
    if (uv_offset + (size_t)uv_stride * (size_t)uv_h > length) {
        uv_offset = (size_t)stride * (size_t)state->height;
    }
    if (uv_offset + (size_t)uv_stride * (size_t)uv_h > length) {
        if (length < (size_t)uv_stride * (size_t)uv_h) {
            buffer->lpVtbl->Unlock(buffer);
            return 0;
        }
        uv_offset = (size_t)length - (size_t)uv_stride * (size_t)uv_h;
    }
    if ((size_t)stride * (size_t)state->height > length) {
        buffer->lpVtbl->Unlock(buffer);
        return 0;
    }
    for (y = 0; y < state->height; ++y) {
        memcpy(dst + (size_t)y * (size_t)y_row, data + (size_t)y * (size_t)stride,
               (size_t)y_row);
    }
    for (y = 0; y < uv_h; ++y) {
        memcpy(dst + (size_t)y_row * (size_t)state->height +
                   (size_t)y * (size_t)uv_row,
               data + (size_t)uv_offset + (size_t)y * (size_t)uv_stride,
               (size_t)uv_row);
    }
    buffer->lpVtbl->Unlock(buffer);
    state->decoded_width = state->width;
    state->decoded_height = state->height;
    state->decoded_stride = y_row;
    state->decoded_uv_stride = uv_row;
    state->decoded_uv_offset = y_row * state->height;
    return 1;
}

/* YUV decode: prefer the decoder's own D3D11 surface (import path); otherwise
 * copy the two planes out of the system-memory sample. */
static wn_media_status mf_decode_yuv(MfSession *state)
{
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *dxgi = NULL;
    DWORD count = 0;
    int release_buffer = 0;
    HRESULT hr;

    if (SUCCEEDED(state->sample->lpVtbl->GetBufferCount(state->sample, &count)) &&
        count == 1) {
        hr = state->sample->lpVtbl->GetBufferByIndex(state->sample, 0, &buffer);
        if (SUCCEEDED(hr) && buffer != NULL) {
            release_buffer = 1;
        } else {
            buffer = NULL;
        }
    }
    if (buffer == NULL) {
        hr = state->sample->lpVtbl->ConvertToContiguousBuffer(state->sample,
                                                              &buffer);
        release_buffer = 1;
    }
    if (buffer == NULL) {
        state->sample->lpVtbl->Release(state->sample);
        state->sample = NULL;
        return WN_MEDIA_CORRUPT;
    }
    if (SUCCEEDED(buffer->lpVtbl->QueryInterface(
            buffer, &IID_IMFDXGIBuffer, (void **)&dxgi)) &&
        dxgi != NULL) {
        ID3D11Texture2D *texture = NULL;
        UINT slice = 0;
        hr = dxgi->lpVtbl->GetResource(dxgi, &IID_ID3D11Texture2D,
                                       (void **)&texture);
        if (SUCCEEDED(hr) && texture != NULL) {
            dxgi->lpVtbl->GetSubresourceIndex(dxgi, &slice);
            dxgi->lpVtbl->Release(dxgi);
            if (release_buffer) {
                buffer->lpVtbl->Release(buffer);
            }
            mf_release_decoded(state);
            mf_release_native(state);
            state->native_texture = texture;
            state->native_slice = slice;
            state->native_sample = state->sample;
            state->sample = NULL;
            if (!state->saw_native) {
                state->saw_native = 1;
                state->hardware = 1;
                InterlockedExchange(&g_mf_hardware_active, 1);
                wn_media_diag_set_hardware(1);
            }
            return WN_MEDIA_OK;
        }
        dxgi->lpVtbl->Release(dxgi);
    }
    /* Software sample: rebuild the pool when the packed size changed. */
    {
        size_t bytes = mf_frame_bytes(state);
        if (state->pool == NULL || state->pool->bytes != bytes) {
            MfPool *pool = mf_pool_create(bytes);
            if (pool == NULL) {
                if (release_buffer) buffer->lpVtbl->Release(buffer);
                state->sample->lpVtbl->Release(state->sample);
                state->sample = NULL;
                return WN_MEDIA_OOM;
            }
            mf_pool_unref(state->pool);
            state->pool = pool;
        }
        mf_release_decoded(state);
        state->decoded = mf_pool_acquire(state->pool);
        if (state->decoded == NULL) {
            if (release_buffer) buffer->lpVtbl->Release(buffer);
            state->sample->lpVtbl->Release(state->sample);
            state->sample = NULL;
            return WN_MEDIA_OOM;
        }
        if (!mf_convert_yuv(state, buffer, state->decoded)) {
            mf_release_decoded(state);
            if (release_buffer) buffer->lpVtbl->Release(buffer);
            state->sample->lpVtbl->Release(state->sample);
            state->sample = NULL;
            return WN_MEDIA_CORRUPT;
        }
    }
    if (release_buffer) {
        buffer->lpVtbl->Release(buffer);
    }
    state->sample->lpVtbl->Release(state->sample);
    state->sample = NULL;
    if (state->hardware && !state->saw_native) {
        /* The D3D manager was requested but MF produced system memory. Report
         * the software path honestly rather than claiming DXVA. */
        state->hardware = 0;
        InterlockedExchange(&g_mf_hardware_active, 0);
        wn_media_diag_set_hardware(0);
        InterlockedIncrement(&g_mf_fallbacks);
    }
    return WN_MEDIA_OK;
}

wn_media_status mf_decode(void *context, wn_media_session *session,
                          const wn_media_packet *packet)
{
    MfSession *state = (MfSession *)session;
    size_t bytes;
    (void)context;
    if (state == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (packet != NULL && packet->type == WN_STREAM_AUDIO) {
        return mf_decode_audio(state);
    }
    if (state->sample == NULL) {
        return WN_MEDIA_AGAIN;
    }
    if (mf_is_yuv(state->output)) {
        return mf_decode_yuv(state);
    }
    bytes = mf_frame_bytes(state);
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
    state->decoded_width = state->width;
    state->decoded_height = state->height;
    state->decoded_stride = state->width * 4;
    state->decoded_uv_stride = 0;
    state->decoded_uv_offset = 0;
    state->sample->lpVtbl->Release(state->sample);
    state->sample = NULL;
    return WN_MEDIA_OK;
}
