/*
 * decoder.c - SourceReader lifecycle, read loop, seek/flush and frame delivery.
 *
 * Private to media/mf: creates and selects the SourceReader, runs ReadSample,
 * rebuilds the reader in software mode after a hardware failure, owns the
 * decoded-frame pool, and hands NV12/P010/BGRA or native leases to the
 * session. No Media Foundation type or helper crosses media_mf.h.
 */
#include "mf_internal.h"

/* --------------------------------------------------------- source reader */

/* Creates a source reader with the video processor enabled so the color
 * converter can output RGB32. `hardware` leaves DXVA enabled; software sets
 * MF_SOURCE_READER_DISABLE_DXVA so a broken driver can always fall back.
 * `advanced` asks for the newer video processor, which is what makes
 * MF_MT_FRAME_SIZE scaling reliable for the one-shot snapshot path. */
HRESULT mf_create_reader_ex(const wchar_t *path, int hardware,
                            int advanced,
                            IMFDXGIDeviceManager *dxgi,
                            IMFSourceReader **out)
{
    IMFAttributes *attributes = NULL;
    HRESULT hr = MFCreateAttributes(&attributes, dxgi != NULL ? 5 : 4);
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
        if (hardware && dxgi != NULL) {
            /* D3D11VA decode: the reader allocates decoder surfaces from this
             * manager and can hand them back without a CPU copy. */
            attributes->lpVtbl->SetUnknown(
                attributes, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)dxgi);
        }
    }
    hr = MFCreateSourceReaderFromURL(path, attributes, out);
    if (attributes != NULL) {
        attributes->lpVtbl->Release(attributes);
    }
    return hr;
}

HRESULT mf_create_reader(const wchar_t *path, int hardware,
                         IMFSourceReader **out)
{
    return mf_create_reader_ex(path, hardware, 0, NULL, out);
}

/* Deselects every stream, then selects video and, when requested, audio.
 * E5b: audio OFF keeps the exact E5a selection (video only). */
HRESULT mf_select_streams(IMFSourceReader *reader, int video, int audio)
{
    HRESULT hr = reader->lpVtbl->SetStreamSelection(
        reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(hr)) {
        return hr;
    }
    if (video) {
        hr = reader->lpVtbl->SetStreamSelection(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
        if (FAILED(hr)) {
            return hr;
        }
    }
    if (audio) {
        /* A file without an audio stream must not fail the open: the session
         * plays video silently (5.4). */
        (void)reader->lpVtbl->SetStreamSelection(
            reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    }
    return S_OK;
}

HRESULT mf_select_video(IMFSourceReader *reader)
{
    return mf_select_streams(reader, 1, 0);
}

/* --------------------------------------------------------------- pool */

MfPool *mf_pool_create(size_t bytes)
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

void mf_pool_unref(MfPool *pool)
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

unsigned char *mf_pool_acquire(MfPool *pool)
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

void mf_pool_release(MfPool *pool, void *buffer)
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

/* ------------------------------------------------------------ read path */

void mf_release_decoded(MfSession *state)
{
    if (state->decoded != NULL) {
        mf_pool_release(state->pool, state->decoded);
        state->decoded = NULL;
    }
}

void mf_release_native(MfSession *state)
{
    if (state->native_texture != NULL) {
        state->native_texture->lpVtbl->Release(state->native_texture);
        state->native_texture = NULL;
    }
    if (state->native_sample != NULL) {
        state->native_sample->lpVtbl->Release(state->native_sample);
        state->native_sample = NULL;
    }
    state->native_slice = 0;
}

void mf_drop_pending(MfSession *state)
{
    if (state->sample != NULL) {
        state->sample->lpVtbl->Release(state->sample);
        state->sample = NULL;
    }
    mf_release_decoded(state);
    mf_release_native(state);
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
    if (state->dxgi_manager != NULL) {
        state->dxgi_manager->lpVtbl->Release(state->dxgi_manager);
        state->dxgi_manager = NULL;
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
    if (FAILED(mf_set_video_output(state, (MfOutput)state->output))) {
        state->reader->lpVtbl->Release(state->reader);
        state->reader = NULL;
        return 0;
    }
    mf_refresh_current(state);
    state->eos = 0;
    state->hardware = 0;
    state->saw_native = 0;
    InterlockedIncrement(&g_mf_fallbacks);
    InterlockedExchange(&g_mf_hardware_active, 0);
    wn_media_diag_set_hardware(0);
    return 1;
}

wn_media_status mf_read(void *context, wn_media_session *session,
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
        DWORD stream = state->audio_enabled
                           ? (DWORD)MF_SOURCE_READER_ANY_STREAM
                           : (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        double t0 = wn_now_ms();
        HRESULT hr = state->reader->lpVtbl->ReadSample(
            state->reader, stream, 0, &actual, &flags, &timestamp, &sample);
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
            /* With ANY_STREAM only the ended stream is dead: audio ending
             * before video must not end the session. Deselect it and keep
             * reading video. */
            if (state->audio_enabled &&
                actual == (DWORD)state->audio_stream_index) {
                state->audio_eos = 1;
                (void)state->reader->lpVtbl->SetStreamSelection(
                    state->reader, actual, FALSE);
                continue;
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
            if (state->audio_enabled &&
                actual == (DWORD)state->audio_stream_index) {
                mf_refresh_audio(state);
            } else {
                mf_refresh_current(state);
            }
        }
        if (sample == NULL) {
            continue; /* stream tick or an ignored stream */
        }
        if (state->audio_enabled &&
            actual == (DWORD)state->audio_stream_index) {
            memset(out, 0, sizeof(*out));
            out->struct_size = (uint32_t)sizeof(*out);
            out->stream = actual;
            out->type = WN_STREAM_AUDIO;
            out->pts_us = (int64_t)(timestamp / 10);
            if (SUCCEEDED(sample->lpVtbl->GetSampleDuration(
                    sample, &sample_duration)) &&
                sample_duration > 0) {
                out->duration_us = (int64_t)(sample_duration / 10);
            }
            out->token = (void *)state;
            state->audio_sample = sample;
            state->audio_pts_us = out->pts_us;
            state->audio_duration_us = out->duration_us;
            return WN_MEDIA_OK;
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

static void mf_frame_release(void *context, void *object)
{
    mf_pool_release((MfPool *)context, object);
}

static void mf_native_release(void *context, void *object)
{
    (void)context;
    if (object != NULL) {
        ((IMFSample *)object)->lpVtbl->Release((IMFSample *)object);
    }
}

wn_media_status mf_receive_video(void *context,
                                 wn_media_session *session,
                                 wn_video_frame *out)
{
    MfSession *state = (MfSession *)session;
    int rot;
    int display_w;
    int display_h;
    (void)context;
    if (state == NULL || out == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (state->native_sample == NULL && state->decoded == NULL) {
        return WN_MEDIA_AGAIN;
    }
    rot = state->rotation;
    display_w = (rot == 90 || rot == 270) ? state->height : state->width;
    display_h = (rot == 90 || rot == 270) ? state->width : state->height;
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->coded_width = state->width;
    out->coded_height = state->height;
    out->display_width = display_w;
    out->display_height = display_h;
    out->rotation_deg = (uint32_t)rot;
    out->pts_us = state->pts_us;
    out->duration_us = state->duration_us;
    out->flags = 0;
    out->color = state->info.video.color;
    if (state->native_sample != NULL) {
        out->format = WN_PIXEL_NATIVE;
        out->planes = 0;
        out->native_texture = state->native_texture;
        out->native_kind = WN_NATIVE_D3D11;
        out->native_slice = state->native_slice;
        out->lease.object = state->native_sample;
        out->lease.release = mf_native_release;
        out->lease.context = NULL;
        state->native_sample = NULL;
        /* The sample owns the decoder surface; the sink AddRefs the texture
         * before the core releases this lease. */
        if (state->native_texture != NULL) {
            state->native_texture->lpVtbl->Release(state->native_texture);
            state->native_texture = NULL;
        }
        state->native_slice = 0;
        return WN_MEDIA_OK;
    }
    out->format = (uint32_t)state->output;
    if (mf_is_yuv(state->output)) {
        out->planes = 2;
        out->plane[0].data = state->decoded;
        out->plane[0].stride = state->decoded_stride;
        out->plane[0].width = state->decoded_width;
        out->plane[0].height = state->decoded_height;
        out->plane[1].data = state->decoded + state->decoded_uv_offset;
        out->plane[1].stride = state->decoded_uv_stride;
        out->plane[1].width = (state->decoded_width + 1) / 2;
        out->plane[1].height = (state->decoded_height + 1) / 2;
    } else {
        out->planes = 1;
        out->plane[0].data = state->decoded;
        out->plane[0].stride = state->width * 4;
        out->plane[0].width = state->width;
        out->plane[0].height = state->height;
    }
    out->native_texture = NULL;
    out->native_kind = WN_NATIVE_NONE;
    out->native_slice = 0;
    out->lease.object = state->decoded;
    out->lease.release = mf_frame_release;
    out->lease.context = state->pool;
    state->decoded = NULL;
    return WN_MEDIA_OK;
}

wn_media_status mf_seek(void *context, wn_media_session *session,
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
    mf_drop_audio(state);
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
    hr = state->reader->lpVtbl->SetCurrentPosition(state->reader, &mf_guid_null,
                                                   &position);
    if (FAILED(hr)) {
        return mf_status(hr);
    }
    state->last_read_pts_us = pts_us;
    state->eos = 0;
    return WN_MEDIA_OK;
}

wn_media_status mf_flush(void *context, wn_media_session *session)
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
    mf_drop_audio(state);
    state->eos = 0;
    return WN_MEDIA_OK;
}
