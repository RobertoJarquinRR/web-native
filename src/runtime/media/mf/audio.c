/*
 * audio.c - Media Foundation audio stream output (E5b).
 *
 * The same SourceReader that decodes video also exposes the first audio
 * stream. read() asks for ANY_STREAM and tags the packet; this unit opens the
 * audio output type (float32, PCM16 fallback), packs each decoded sample into
 * a pooled buffer and hands it to receive_audio(). No public ABI changes: the
 * engine's own resampler converts the frame to the device mix format.
 */
#include "mf_internal.h"

#define MF_AUDIO_POOL_BYTES (256u * 1024u)

static uint32_t mf_audio_codec_from_guid(const GUID *subtype)
{
    if (IsEqualGUID(subtype, &MFAudioFormat_AAC)) {
        return WN_CODEC_AAC;
    }
    if (IsEqualGUID(subtype, &MFAudioFormat_MP3)) {
        return WN_CODEC_MP3;
    }
    if (IsEqualGUID(subtype, &MFAudioFormat_FLAC)) {
        return WN_CODEC_FLAC;
    }
    if (IsEqualGUID(subtype, &MFAudioFormat_Vorbis)) {
        return WN_CODEC_VORBIS;
    }
    return WN_CODEC_UNKNOWN;
}

int32_t mf_find_audio_stream(IMFSourceReader *reader)
{
    int32_t index;
    if (reader == NULL) {
        return -1;
    }
    for (index = 0; index < 32; ++index) {
        IMFMediaType *native = NULL;
        GUID major;
        HRESULT hr = reader->lpVtbl->GetNativeMediaType(
            reader, (DWORD)index, 0, &native);
        if (FAILED(hr) || native == NULL) {
            break;
        }
        memset(&major, 0, sizeof(major));
        hr = native->lpVtbl->GetGUID(native, &MF_MT_MAJOR_TYPE, &major);
        native->lpVtbl->Release(native);
        if (SUCCEEDED(hr) && IsEqualGUID(&major, &MFMediaType_Audio)) {
            return index;
        }
    }
    return -1;
}

void mf_read_audio_info(IMFSourceReader *reader, wn_media_info *info)
{
    int32_t index;
    if (reader == NULL || info == NULL) {
        return;
    }
    index = mf_find_audio_stream(reader);
    if (index < 0) {
        return;
    }
    {
        IMFMediaType *native = NULL;
        GUID subtype;
        UINT32 rate = 0;
        UINT32 channels = 0;
        if (FAILED(reader->lpVtbl->GetNativeMediaType(reader, (DWORD)index, 0,
                                                      &native)) ||
            native == NULL) {
            return;
        }
        memset(&subtype, 0, sizeof(subtype));
        native->lpVtbl->GetGUID(native, &MF_MT_SUBTYPE, &subtype);
        (void)native->lpVtbl->GetUINT32(native, &MF_MT_AUDIO_SAMPLES_PER_SECOND,
                                        &rate);
        (void)native->lpVtbl->GetUINT32(native, &MF_MT_AUDIO_NUM_CHANNELS,
                                        &channels);
        native->lpVtbl->Release(native);
        info->audio.struct_size = (uint32_t)sizeof(info->audio);
        info->audio.type = WN_STREAM_AUDIO;
        info->audio.codec = mf_audio_codec_from_guid(&subtype);
        info->audio.index = index;
        info->audio.duration_us = info->duration_us;
        info->audio.sample_rate = (int32_t)rate;
        info->audio.channels = (int32_t)channels;
        info->stream_count += 1;
    }
}

static HRESULT mf_try_audio_type(IMFSourceReader *reader, const GUID *subtype,
                                 IMFMediaType **out)
{
    IMFMediaType *type = NULL;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr) || type == NULL) {
        return FAILED(hr) ? hr : E_OUTOFMEMORY;
    }
    (void)type->lpVtbl->SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    (void)type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, subtype);
    hr = reader->lpVtbl->SetCurrentMediaType(
        reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, type);
    type->lpVtbl->Release(type);
    if (SUCCEEDED(hr) && out != NULL) {
        (void)reader->lpVtbl->GetCurrentMediaType(
            reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, out);
    }
    return hr;
}

void mf_refresh_audio(MfSession *state)
{
    IMFMediaType *current = NULL;
    UINT32 rate = 0;
    UINT32 channels = 0;
    UINT32 bits = 0;
    UINT32 align = 0;
    UINT32 mask = 0;
    if (state == NULL || state->reader == NULL ||
        FAILED(state->reader->lpVtbl->GetCurrentMediaType(
            state->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM,
            &current)) ||
        current == NULL) {
        return;
    }
    (void)current->lpVtbl->GetUINT32(current, &MF_MT_AUDIO_SAMPLES_PER_SECOND,
                                     &rate);
    (void)current->lpVtbl->GetUINT32(current, &MF_MT_AUDIO_NUM_CHANNELS,
                                     &channels);
    (void)current->lpVtbl->GetUINT32(current, &MF_MT_AUDIO_BITS_PER_SAMPLE,
                                     &bits);
    (void)current->lpVtbl->GetUINT32(current, &MF_MT_AUDIO_BLOCK_ALIGNMENT,
                                     &align);
    (void)current->lpVtbl->GetUINT32(current, &MF_MT_AUDIO_CHANNEL_MASK,
                                     &mask);
    if (rate > 0 && channels > 0) {
        state->audio_rate = (int32_t)rate;
        state->audio_channels = (int32_t)channels;
        state->audio_bits = (int32_t)bits;
        state->audio_block_align = (int32_t)align;
        state->audio_format = bits == 32 ? WN_SAMPLE_F32 : WN_SAMPLE_S16;
        state->audio_mask = mask;
    }
    current->lpVtbl->Release(current);
}

HRESULT mf_set_audio_output(MfSession *state)
{
    IMFMediaType *current = NULL;
    HRESULT hr;
    if (state == NULL || state->reader == NULL) {
        return E_FAIL;
    }
    hr = mf_try_audio_type(state->reader, &MFAudioFormat_Float, &current);
    if (FAILED(hr) || current == NULL) {
        hr = mf_try_audio_type(state->reader, &MFAudioFormat_PCM, &current);
    }
    if (FAILED(hr) || current == NULL) {
        if (current != NULL) {
            current->lpVtbl->Release(current);
        }
        return FAILED(hr) ? hr : E_FAIL;
    }
    current->lpVtbl->Release(current);
    mf_refresh_audio(state);
    if (state->audio_rate <= 0 || state->audio_channels <= 0 ||
        (state->audio_format == WN_SAMPLE_S16 && state->audio_bits != 16)) {
        return E_FAIL;
    }
    state->audio_stream_index = mf_find_audio_stream(state->reader);
    state->audio_pool = mf_pool_create(MF_AUDIO_POOL_BYTES);
    if (state->audio_pool == NULL) {
        return E_OUTOFMEMORY;
    }
    state->audio_enabled = 1;
    return S_OK;
}

void mf_drop_audio(MfSession *state)
{
    if (state == NULL) {
        return;
    }
    if (state->audio_sample != NULL) {
        state->audio_sample->lpVtbl->Release(state->audio_sample);
        state->audio_sample = NULL;
    }
    if (state->audio_buffer != NULL) {
        mf_pool_release(state->audio_pool, state->audio_buffer);
        state->audio_buffer = NULL;
    }
    state->audio_ready = 0;
    state->audio_frames = 0;
}

wn_media_status mf_decode_audio(MfSession *state)
{
    IMFMediaBuffer *buffer = NULL;
    BYTE *data = NULL;
    DWORD length = 0;
    int32_t frame_bytes;
    int32_t frames;
    unsigned char *copy;
    HRESULT hr;

    if (state == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (state->audio_sample == NULL) {
        return WN_MEDIA_AGAIN;
    }
    if (state->audio_pool == NULL || state->audio_channels <= 0 ||
        state->audio_bits <= 0) {
        mf_drop_audio(state);
        return WN_MEDIA_CORRUPT;
    }
    hr = state->audio_sample->lpVtbl->ConvertToContiguousBuffer(
        state->audio_sample, &buffer);
    if (FAILED(hr) || buffer == NULL) {
        mf_drop_audio(state);
        return WN_MEDIA_CORRUPT;
    }
    hr = buffer->lpVtbl->Lock(buffer, &data, NULL, &length);
    if (FAILED(hr) || data == NULL) {
        buffer->lpVtbl->Release(buffer);
        mf_drop_audio(state);
        return WN_MEDIA_CORRUPT;
    }
    frame_bytes = state->audio_channels * (state->audio_bits / 8);
    frames = frame_bytes > 0 ? (int32_t)(length / (DWORD)frame_bytes) : 0;
    if (frames <= 0 || length > MF_AUDIO_POOL_BYTES) {
        buffer->lpVtbl->Unlock(buffer);
        buffer->lpVtbl->Release(buffer);
        mf_drop_audio(state);
        return WN_MEDIA_CORRUPT;
    }
    copy = mf_pool_acquire(state->audio_pool);
    if (copy == NULL) {
        buffer->lpVtbl->Unlock(buffer);
        buffer->lpVtbl->Release(buffer);
        mf_drop_audio(state);
        return WN_MEDIA_OOM;
    }
    memcpy(copy, data, (size_t)length);
    buffer->lpVtbl->Unlock(buffer);
    buffer->lpVtbl->Release(buffer);
    mf_drop_audio(state);
    state->audio_buffer = copy;
    state->audio_frames = frames;
    state->audio_ready = 1;
    return WN_MEDIA_OK;
}

static void mf_audio_release(void *context, void *object)
{
    mf_pool_release((MfPool *)context, object);
}

wn_media_status mf_receive_audio(void *context, wn_media_session *session,
                                 wn_audio_frame *out)
{
    MfSession *state = (MfSession *)session;
    (void)context;
    if (state == NULL || out == NULL) {
        return WN_MEDIA_INTERNAL;
    }
    if (!state->audio_ready || state->audio_buffer == NULL) {
        return WN_MEDIA_AGAIN;
    }
    memset(out, 0, sizeof(*out));
    out->struct_size = (uint32_t)sizeof(*out);
    out->sample_format = state->audio_format;
    out->sample_rate = state->audio_rate;
    out->channels = state->audio_channels;
    out->channel_mask = state->audio_mask;
    out->frame_count = state->audio_frames;
    out->data = state->audio_buffer;
    out->pts_us = state->audio_pts_us;
    out->lease.object = state->audio_buffer;
    out->lease.release = mf_audio_release;
    out->lease.context = state->audio_pool;
    state->audio_buffer = NULL;
    state->audio_ready = 0;
    return WN_MEDIA_OK;
}
