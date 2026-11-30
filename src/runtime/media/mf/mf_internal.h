/*
 * mf_internal.h - private surface of the Media Foundation provider.
 *
 * Shared only inside src/runtime/media/mf/. media_mf.h stays the provider's
 * contract with the composition and the tools; include/webnative_media.h is
 * untouched. No Media Foundation, D3D11 or COM type crosses this directory.
 *
 * provider.c is the single translation unit that includes <initguid.h>, so
 * every GUID used by the provider is defined there and the other modules see
 * the regular extern declarations from the SDK headers (mfuuid.lib is linked
 * as before).
 *
 * The unit layout is: provider.c (registration, lifecycle, metadata),
 * decoder.c (SourceReader, read loop, seek/flush, frame delivery, pool),
 * formats.c (output negotiation, strides, NV12/P010/BGRA conversion) and
 * snapshot.c (one-shot extraction).
 */
#ifndef WN_MEDIA_MF_INTERNAL_H
#define WN_MEDIA_MF_INTERNAL_H

#include <windows.h>

#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propidl.h>

#include <stddef.h>
#include <stdint.h>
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

/* Session output format (docs/media-v1.md §4.3–4.5). */
typedef enum {
    MF_OUT_BGRA = 0,   /* RGB32/ARGB32 fallback */
    MF_OUT_NV12 = 1,
    MF_OUT_P010 = 2
} MfOutput;

typedef struct {
    IMFSourceReader *reader;
    wchar_t *path;          /* owned; needed for a software fallback reopen */
    wn_media_info info;
    IMFSample *sample;      /* pending sample returned by read() */
    int64_t pts_us;
    int64_t duration_us;
    unsigned char *decoded; /* packed frame produced by decode() */
    int width;              /* visible width (unrotated) */
    int height;             /* visible height (unrotated) */
    int coded_width;        /* negotiated buffer width */
    int coded_height;       /* negotiated buffer height */
    int stride;             /* Y/RGB row pitch in bytes (abs) */
    int uv_stride;          /* UV plane row pitch in bytes (abs) */
    int output;             /* MfOutput */
    int bit10;              /* 1 for P010 */
    int rotation;           /* container rotation: 0/90/180/270 */
    int eos;
    int com_owned;
    int mf_started;
    int hardware;           /* 1 = DXVA/D3D manager requested and opened */
    int saw_native;         /* first hardware sample was a DXGI surface */
    int frames_read;
    int fallbacks;
    int64_t last_read_pts_us; /* last sample handed to read() */
    MfPool *pool;

    /* Decoded software frame geometry. */
    int decoded_width;
    int decoded_height;
    int decoded_stride;
    int decoded_uv_stride;
    int decoded_uv_offset;

    /* D3D11VA import: manager, pending surface and sample. */
    IMFDXGIDeviceManager *dxgi_manager;
    UINT dxgi_token;
    ID3D11Texture2D *native_texture;
    IMFSample *native_sample;
    UINT native_slice;

    /* E5b audio: a second selected stream on the same SourceReader. The read
     * loop uses ANY_STREAM when audio is enabled and hands audio packets to
     * decode/receive_audio; the video path is unchanged. */
    int audio_enabled;
    int32_t audio_stream_index;   /* real SourceReader stream index, -1 none */
    int audio_eos;
    int32_t audio_rate;
    int32_t audio_channels;
    int32_t audio_bits;
    int32_t audio_block_align;
    uint32_t audio_format;        /* WN_SAMPLE_F32 / WN_SAMPLE_S16 */
    uint32_t audio_mask;
    IMFSample *audio_sample;      /* pending sample returned by read() */
    int64_t audio_pts_us;
    int64_t audio_duration_us;
    unsigned char *audio_buffer;  /* packed decoded frame (pending) */
    int32_t audio_frames;
    int audio_ready;
    MfPool *audio_pool;
} MfSession;

/* --------------------------------------------------------- diagnostics */
/* Process-wide counters owned by provider.c; the diagnostics accessors in
 * media_mf.h read the same values they read before the split. */
extern volatile LONG g_mf_hardware_active;
extern volatile LONG g_mf_fallbacks;
extern volatile LONG g_mf_pool_allocs;
extern volatile LONG g_mf_pool_reuses;
extern volatile LONG g_mf_read_count;
extern volatile LONG g_mf_read_ms_x1000;
extern volatile LONG g_mf_read_worst_x1000;
extern volatile LONG g_mf_snap_created;
extern volatile LONG g_mf_snap_released;
extern volatile LONG g_mf_output_format;
extern const GUID mf_guid_null;

/* ------------------------------------------------------------ provider.c */
int mf_enter(MfRuntime *rt);
void mf_leave(MfRuntime *rt);
wn_media_status mf_status(HRESULT hr);
wchar_t *mf_wide_path(const char *path);
void mf_frame_size(IMFMediaType *type, UINT32 *width, UINT32 *height);
int mf_software_forced(void);
wn_media_status mf_read_info(IMFSourceReader *reader, const char *path,
                             wn_media_info *out, int *out_bit10);
void mf_read_audio_info(IMFSourceReader *reader, wn_media_info *info);
int32_t mf_find_audio_stream(IMFSourceReader *reader);

/* ------------------------------------------------------------- decoder.c */
HRESULT mf_create_reader_ex(const wchar_t *path, int hardware, int advanced,
                            IMFDXGIDeviceManager *dxgi, IMFSourceReader **out);
HRESULT mf_create_reader(const wchar_t *path, int hardware,
                         IMFSourceReader **out);
HRESULT mf_select_video(IMFSourceReader *reader);
HRESULT mf_select_streams(IMFSourceReader *reader, int video, int audio);
MfPool *mf_pool_create(size_t bytes);
void mf_pool_unref(MfPool *pool);
unsigned char *mf_pool_acquire(MfPool *pool);
void mf_pool_release(MfPool *pool, void *buffer);
void mf_release_decoded(MfSession *state);
void mf_release_native(MfSession *state);
void mf_drop_pending(MfSession *state);
wn_media_status mf_read(void *context, wn_media_session *session,
                        wn_media_packet *out);
wn_media_status mf_receive_video(void *context, wn_media_session *session,
                                 wn_video_frame *out);
wn_media_status mf_receive_audio(void *context, wn_media_session *session,
                                 wn_audio_frame *out);
wn_media_status mf_seek(void *context, wn_media_session *session,
                        int64_t pts_us, uint32_t flags);
wn_media_status mf_flush(void *context, wn_media_session *session);

/* ------------------------------------------------------------- formats.c */
int mf_is_yuv(int output);
int mf_row_bytes(int output, int width);
size_t mf_frame_bytes(const MfSession *state);
void mf_refresh_current(MfSession *state);
HRESULT mf_set_video_output(MfSession *state, MfOutput want);

/* --------------------------------------------------------------- audio.c */
HRESULT mf_set_audio_output(MfSession *state);
void mf_refresh_audio(MfSession *state);
wn_media_status mf_decode_audio(MfSession *state);
void mf_drop_audio(MfSession *state);
wn_media_status mf_decode(void *context, wn_media_session *session,
                          const wn_media_packet *packet);

#endif /* WN_MEDIA_MF_INTERNAL_H */
