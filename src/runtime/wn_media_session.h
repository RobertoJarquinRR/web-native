/*
 * wn_media_session.h - the media session records shared with the core.
 *
 * Private to the engine, never installed under include/. A <video> node
 * carries one WnMediaNode by value inside the core node arena, so the core and
 * the media session modules must agree on the exact layout: this header is the
 * single definition and core/wn_core_internal.h includes it. The session
 * modules in media/session/ include it directly and reach the core only
 * through the accessors declared in media/session/session_internal.h.
 */
#ifndef WN_MEDIA_SESSION_H
#define WN_MEDIA_SESSION_H

#include <stdint.h>

#include "wn_media.h"

#define WN_MEDIA_EVENT_QUEUE 16
#define WN_MEDIA_EVENT_DETAIL 256

/* Media-v1 §3.6: media -> UI events are a bounded 64-slot ring. In worker
 * mode the media thread is the producer and the UI drains it on tick; the
 * session driver forwards each entry to the core event ring below. */
#define WN_MEDIA_WORKER_EVENT_QUEUE 64

typedef struct {
    int type;                    /* wn_media_event_type */
    int state;                   /* WN_MEDIA_STATE_* */
    int error;                   /* wn_media_status */
    int64_t position_us;
    int64_t duration_us;
    char detail[WN_MEDIA_EVENT_DETAIL];
} WnMediaWorkerEvent;

/* Snapshot of one registry entry. A session copies the chain when it opens so
 * the worker never dereferences the core or a registry that the UI could be
 * mutating/destroying (docs/media-v1.md §3.4, §3.6). */
typedef struct {
    const wn_media_provider_ops *ops;
    void *context;
} WnMediaProviderRef;

/* ABI v8: live media state per node. The blob only carries intent; position,
 * volume, mute and loop belong to the running core. `session` is allocated on
 * the first open and owns the provider handle, the decoded-frame queue and the
 * texture id of the last presented frame. A clone copies the intent and starts
 * with a NULL session, as the contract requires. */
/* 6 decoded frames, drop the oldest (§3.6). The byte budget below lowers the
 * effective capacity for very large frames. */
#define WN_MEDIA_VIDEO_RING 6

typedef struct {
    wn_video_frame frame;   /* plane pointers owned by the provider lease */
    int serial;             /* session serial at decode time */
    int used;
} WnMediaFrameSlot;

/* E5b per-session audio output. All sink calls except gain/pause/state/clock
 * happen on the media thread; the UI side owns the events and the clock
 * selection. Zeroed by calloc and torn down by wn_media_audio_close(). */
typedef struct {
    const wn_audio_backend *backend;  /* snapshot at open (may be NULL) */
    const wn_audio_sink_ops *ops;     /* live sink, NULL when closed */
    void *context;

    int enabled;              /* decode audio for this session (mode != OFF) */
    int present;              /* info.audio.type == WN_STREAM_AUDIO */
    int muted;                /* open intent: gain 0, still decoded */
    int open;                 /* sink open and usable */
    int paused;               /* device stopped */
    int failed;               /* gave up after the retry budget */
    int want;                 /* decode/write is expected (PLAYING) */
    float gain;               /* effective 0..1 (muted => 0) */
    int retry_count;
    int recover_request;      /* worker must close/reopen the sink */
    int64_t retry_at_us;

    int32_t stream_index;     /* provider audio stream index, -1 unknown */
    int32_t src_rate, src_channels;
    uint32_t src_format;      /* wn_sample_format of the last decoded frame */
    uint32_t src_mask;
    int32_t dev_rate, dev_channels;
    uint32_t dev_format;
    uint32_t dev_mask;

    int converter_valid;
    wn_audio_converter converter;
    float *scratch;           /* interleaved f32 for write() */
    int32_t scratch_capacity; /* destination frames */

    int32_t sink_state;       /* WN_AUDIO_SINK_* */
    int32_t state;            /* wn_audio_state */
    int64_t clock_us;         /* last audible clock read */
    int64_t latency_us;
    int64_t written_frames;   /* destination frames handed to the sink */
    int32_t underruns;
    int32_t device_changes;
    int32_t resyncs;
    int64_t max_drift_us;
    int64_t drift_since_us;
    int64_t last_drift_us;

    int lost_pending;         /* UI tick must emit AUDIO_DEVICE_LOST */
    int restored_pending;     /* UI tick must emit AUDIO_DEVICE_RESTORED */
    int was_master;           /* previous clock selection (re-anchor edge) */
    char detail[WN_MEDIA_EVENT_DETAIL]; /* last typed reason */
} WnMediaAudio;

typedef struct {
    const wn_media_provider_ops *ops;
    void *context;
    wn_media_session *session;   /* provider handle, owned by this record */

    int64_t anchor_wall_us;      /* virtual clock anchor (play/seek) */
    int64_t anchor_position_us;
    int64_t seek_target_us;
    int64_t last_progress_position_us;
    int serial;                  /* bumps on seek/flush */
    int eof;
    int resume_playing;          /* SEEKING -> PLAYING when set */
    int decode_one;              /* preload=auto: decode one frame, stay paused */

    WnMediaFrameSlot frames[WN_MEDIA_VIDEO_RING]; /* decoded ring, oldest at 0 */
    int frame_count;
    int queue_capacity;          /* effective ring size (memory capped) */

    /* E5a1 measured playback metrics. decode_ms_* are written by the worker
     * under thread_mutex; the upload/seek/first-frame values are UI-thread
     * only but live here so wn_core_media_metrics has one source. */
    int decoded_frames;          /* frames produced by receive_video */
    double decode_ms_last, decode_ms_worst;
    double upload_ms_last, upload_ms_worst;
    double seek_ms_last, seek_ms_worst;
    int seek_count;              /* seeks completed by presenting a frame */
    int64_t seek_start_wall_us;  /* wall clock of the last seek request */
    int seek_pending;            /* SEEKING until the first frame is shown */
    int buffering_count;         /* PLAYING -> BUFFERING transitions */
    int hardware_decode;         /* provider reports accelerated decode */
    int native_imports;          /* decoder surfaces imported by the sink */
    double import_ms_last, import_ms_worst;
    int64_t first_frame_wall_us; /* open-request wall clock */
    double first_frame_ms;       /* open request -> first presented frame */

    /* E5a worker mode. The fields below are always present so all translation
     * units share one layout; only sessions opened while core->media_threads is
     * set use them. Mutex/cond/handle are opaque (Win32) and owned here. */
    int threaded;                /* 1 = provider calls run on the worker */
    void *thread_handle;         /* HANDLE */
    void *thread_mutex;          /* CRITICAL_SECTION * */
    void *thread_cond;           /* CONDITION_VARIABLE * */
    int thread_running;
    int thread_stop;             /* cancel requested by close */
    int thread_opened;           /* 0 pending, 1 OPENED, -1 ERROR */
    int thread_opened_applied;
    wn_media_info thread_info;
    int thread_error;
    char thread_detail[WN_MEDIA_EVENT_DETAIL];
    char *thread_src;            /* owned copy; valid on the media thread */
    WnMediaProviderRef *thread_providers;
    int thread_provider_count;
    int thread_loop;             /* loop hint at open */
    uint32_t allowed_formats;    /* sink formats captured at open */
    uint32_t native_kind;        /* sink native kind captured at open */
    void *native_device;         /* sink D3D11 device (opaque), if any */
    int play_after_open;         /* play() arrived while OPENING */
    int seek_after_open;         /* seek() arrived while OPENING */
    int64_t seek_after_open_target;

    /* UI -> worker scheduling. All protected by thread_mutex. */
    int worker_needs_frames;     /* PLAYING/BUFFERING/SEEKING */
    int worker_decode_one;       /* preload=auto one-shot */
    int64_t worker_clock_us;     /* latest presentation clock */
    int worker_command;          /* 0 none, 1 seek */
    int64_t worker_command_target;
    int worker_command_serial;
    int worker_seeking;          /* drop frames below worker_seek_target */
    int64_t worker_seek_target;
    int worker_dropped;          /* frames dropped on the media thread */
    int worker_pending_valid;    /* a read packet held back by clock pacing */
    wn_media_packet worker_packet; /* token owned by the provider until decode */

    WnMediaWorkerEvent worker_events[WN_MEDIA_WORKER_EVENT_QUEUE];
    int worker_event_head;
    int worker_event_tail;
    int worker_event_count;

    /* E5b audio output. Declared by value so the session layout is fixed
     * across translation units; the sink context it points to is heap
     * allocated per session and released by wn_media_audio_close(). */
    WnMediaAudio audio;
} WnMediaSession;

typedef struct {
    int state;                   /* WN_MEDIA_STATE_* */
    int error;                   /* wn_media_status */
    int64_t position_us;
    /* 3.9: a seek() while IDLE only fixes the start position. It is kept
     * here, apart from position_us, because every open resets position_us: a
     * closed session must never resurrect its old position. begin_open()
     * consumes the flag once, and close/fail/set_source clear it. */
    int64_t pending_start_us;
    unsigned char has_pending_start;
    int64_t duration_us;
    uint32_t stream_flags;       /* WN_MEDIA_INFO_* */
    float volume;                /* 0..1 */
    unsigned char muted;
    unsigned char loop;
    char *source_override;       /* owned; replaces the blob src */
    WnMediaSession *session;     /* owned; NULL when IDLE/ERROR */
    unsigned char auto_open;     /* preload>=metadata or autoplay pending */
    float intrinsic_w, intrinsic_h; /* provider/open size; 0 = unknown */

    /* Last frame uploaded to the renderer. Owned by the sink; paint copies the
     * id into a video batch. Kept across ERROR (an already presented frame is
     * never replaced by the poster), released on close/set_source/destroy. */
    uint64_t frame_texture;
    uint32_t frame_format;
    uint32_t frame_color;
    uint32_t frame_rotation;   /* 0/90/180/270 from the container */
    int64_t frame_pts_us;
    int64_t frame_duration_us;
    int64_t frame_interval_us;
    int frame_width, frame_height;
    unsigned char first_frame_seen;
    int presented;
    int dropped;

    /* Native <video controls> (E8). `control_focus` is the internal media
     * keyboard focus (only one video at a time); `control_drag` is the active
     * seek/volume drag part. Both live here so closing/removing the node
     * clears them with the rest of the record. */
    unsigned char control_focus;
    unsigned char control_drag;   /* wn_media_control_part */
    /* Position the native <video controls> bar was last painted at. The bar is
     * clock-driven (time text and progress fill), so the view repaints it on a
     * coarse cadence while the frame texture is retargeted in place. */
    int64_t controls_paint_us;

    /* E7b subtitle overlay snapshot. The host-owned track set (parsed sidecars,
     * selection and delay) lives in the view; the UI thread resolves the active
     * cues against the session clock before paint and leaves the composed text
     * here. The pointer is borrowed from the view and stays valid until the
     * next resolve; paint only reads it. Not part of the blob or the ABI. */
    const char *subtitle_text;
    uint32_t subtitle_text_length;
    unsigned char subtitle_active;
} WnMediaNode;

typedef struct {
    int node;
    int type;                    /* wn_media_event_type */
    int state;                   /* WN_MEDIA_STATE_* */
    int error;                   /* wn_media_status */
    int64_t position_us;
    int64_t duration_us;
    char detail[WN_MEDIA_EVENT_DETAIL];
} WnMediaPendingEvent;

#endif /* WN_MEDIA_SESSION_H */
