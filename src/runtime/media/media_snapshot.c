/*
 * media_snapshot.c - the E5a2 one-shot snapshot entry point.
 *
 * wn_media_snapshot_file() decodes one frame from a local file straight
 * through the provider, outside the session, and returns it as a
 * wn_video_frame. It moved out of media_core.c under the file-size rule with
 * the signature, the error strings and the status mapping unchanged; the
 * session modules never call it.
 */
#include <string.h>

#include "webnative.h"
#include "wn_internal.h"
#include "wn_media.h"

#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
#  include "media_mf.h"
#endif

/* ------------------------------------------------------ E5a2 snapshot */

static const char *media_status_label(wn_media_status status)
{
    switch (status) {
    case WN_MEDIA_AGAIN:
        return "WN_MEDIA_AGAIN";
    case WN_MEDIA_EOF:
        return "WN_MEDIA_EOF";
    case WN_MEDIA_UNSUPPORTED_CONTAINER:
        return "WN_MEDIA_UNSUPPORTED_CONTAINER";
    case WN_MEDIA_UNSUPPORTED_CODEC:
        return "WN_MEDIA_UNSUPPORTED_CODEC";
    case WN_MEDIA_IO:
        return "WN_MEDIA_IO";
    case WN_MEDIA_CORRUPT:
        return "WN_MEDIA_CORRUPT";
    case WN_MEDIA_OOM:
        return "WN_MEDIA_OOM";
    case WN_MEDIA_CANCELLED:
        return "WN_MEDIA_CANCELLED";
    case WN_MEDIA_GPU:
        return "WN_MEDIA_GPU";
    case WN_MEDIA_INTERNAL:
        return "WN_MEDIA_INTERNAL";
    case WN_MEDIA_OK:
    default:
        return "WN_MEDIA_OK";
    }
}

/* wn_status cannot carry WN_MEDIA_* values: the public surface is wn_status.
 * The mapping is deterministic and wn_last_error() keeps the precise provider
 * cause, e.g. "wn_media_snapshot_file: WN_MEDIA_UNSUPPORTED_CONTAINER". */
static wn_status media_snapshot_status(wn_media_status status)
{
    switch (status) {
    case WN_MEDIA_OK:
        return WN_OK;
    case WN_MEDIA_IO:
        return WN_ERR_IO;
    case WN_MEDIA_UNSUPPORTED_CONTAINER:
    case WN_MEDIA_UNSUPPORTED_CODEC:
        return WN_ERR_UNSUPPORTED;
    case WN_MEDIA_CORRUPT:
        return WN_ERR_PARSE;
    case WN_MEDIA_OOM:
        return WN_ERR_OUT_OF_MEMORY;
    case WN_MEDIA_GPU:
        return WN_ERR_GPU;
    case WN_MEDIA_CANCELLED:
    case WN_MEDIA_AGAIN:
    case WN_MEDIA_EOF:
    case WN_MEDIA_INTERNAL:
    default:
        return WN_ERR_INTERNAL;
    }
}

WN_API wn_status wn_media_snapshot_file(const char *path_utf8,
                                        int64_t position_us,
                                        int32_t max_width, int32_t max_height,
                                        wn_video_frame *out_frame)
{
    wn_media_status media;

    if (out_frame == NULL) {
        wn_clear_error();
        wn_set_error("wn_media_snapshot_file: out_frame is NULL");
        return WN_ERR_INVALID_ARGUMENT;
    }
    memset(out_frame, 0, sizeof(*out_frame));
    wn_clear_error();
    if (path_utf8 == NULL || path_utf8[0] == '\0') {
        wn_set_error("wn_media_snapshot_file: path is NULL or empty");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (strstr(path_utf8, "://") != NULL) {
        wn_set_error("wn_media_snapshot_file: local files only");
        return WN_ERR_UNSUPPORTED;
    }
    if (max_width < 0 || max_height < 0) {
        wn_set_error("wn_media_snapshot_file: negative max_width/max_height");
        return WN_ERR_INVALID_ARGUMENT;
    }
    if (position_us < 0) {
        position_us = 0;
    }
#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
    media = wn_media_mf_snapshot_file(path_utf8, position_us, max_width,
                                      max_height, out_frame);
#else
    media = WN_MEDIA_UNSUPPORTED_CONTAINER;
#endif
    if (media != WN_MEDIA_OK) {
        memset(out_frame, 0, sizeof(*out_frame));
        wn_set_error("wn_media_snapshot_file: %s", media_status_label(media));
    }
    return media_snapshot_status(media);
}
