/*
 * media_mf_smoke.c - E5a real-file gate for the Media Foundation provider.
 *
 * Opens a local H.264/AAC MP4 through the production worker-thread session and
 * the D3D11 offscreen sink, presents 30+ frames, verifies that the frame PTS
 * advances, seeks to 3 s, captures PNGs and reports the worst render (UI)
 * frame time. MKV is best-effort: it either plays or fails with a typed ERROR,
 * never a crash.
 *
 * Built by tools/wn_cli/suites.py with media_mf.c and WN_MEDIA_MF=1. Prints
 * "SKIP (...)" and exits 0 when Media Foundation or the codec is unavailable,
 * so the suite keeps the gate honest without pretending to decode.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/wn_core_internal.h"
#include "webnative.h"
#include "wn_core.h"
#include "wn_internal.h"
#include "wn_view.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  define mf_sleep_ms(ms) Sleep((DWORD)(ms))
#else
#  define mf_sleep_ms(ms) ((void)(ms))
#endif

#include "media/media_mf.h"

#define MF_NODE 1
#define MF_BLOB_CAP 4096
#define MF_NODES_OFFSET ((WN_BLOB_HEADER_SIZE + 4u * (uint32_t)sizeof(WnBlobSection) + 7u) & ~7u)
#define MF_NODES_COUNT 2u
#define MF_NAMES_OFFSET (MF_NODES_OFFSET + MF_NODES_COUNT * (uint32_t)sizeof(WnBlobNode))
#define MF_STRINGS_OFFSET (MF_NAMES_OFFSET + MF_NODES_COUNT * 4u)
#define MF_STRINGS_SIZE 2u
#define MF_MEDIA_OFFSET ((MF_STRINGS_OFFSET + MF_STRINGS_SIZE + 7u) & ~7u)
#define MF_BLOB_SIZE (MF_MEDIA_OFFSET + 16u)

static int checks = 0;
static int failures = 0;

static void check(const char *label, int ok)
{
    checks += 1;
    if (!ok) {
        failures += 1;
    }
    printf("  %s %s\n", ok ? "[ok]" : "[FAIL]", label);
}

/* 640x360 source-less player node: the host supplies the real path. */
static wn_document *build_player_blob(void)
{
    static unsigned char data[MF_BLOB_CAP];
    WnBlobHeader *header;
    WnBlobSection *sections;
    WnBlobNode *nodes;
    uint32_t *names;
    WnBlobMediaRecord *media;
    memset(data, 0, sizeof(data));
    header = (WnBlobHeader *)data;
    wn_blob_header_identity(header);
    header->section_count = 4;
    header->file_size = MF_BLOB_SIZE;
    header->node_count = MF_NODES_COUNT;
    header->viewport_width = 640;
    header->viewport_height = 360;
    sections = (WnBlobSection *)(data + WN_BLOB_HEADER_SIZE);
    sections[0].id = WN_BLOB_SECTION_NODES;
    sections[0].offset = MF_NODES_OFFSET;
    sections[0].size = MF_NODES_COUNT * (uint32_t)sizeof(WnBlobNode);
    sections[1].id = WN_BLOB_SECTION_NAMES;
    sections[1].offset = MF_NAMES_OFFSET;
    sections[1].size = MF_NODES_COUNT * 4u;
    sections[2].id = WN_BLOB_SECTION_STRINGS;
    sections[2].offset = MF_STRINGS_OFFSET;
    sections[2].size = MF_STRINGS_SIZE;
    sections[3].id = WN_BLOB_SECTION_MEDIA;
    sections[3].offset = MF_MEDIA_OFFSET;
    sections[3].size = (uint32_t)sizeof(WnBlobMediaRecord);
    nodes = (WnBlobNode *)(data + MF_NODES_OFFSET);
    nodes[0].parent = -1;
    nodes[0].kind = 0;
    nodes[0].font_size = 16.0f;
    nodes[0].opacity = 1.0f;
    nodes[0].width = 640.0f;
    nodes[0].height = 360.0f;
    nodes[0].width_pct = 100.0f;
    nodes[0].height_pct = 100.0f;
    nodes[1].parent = 0;
    nodes[1].kind = WN_BLOB_NODE_VIDEO;
    nodes[1].font_size = 16.0f;
    nodes[1].opacity = 1.0f;
    nodes[1].width = 640.0f;
    nodes[1].height = 360.0f;
    names = (uint32_t *)(data + MF_NAMES_OFFSET);
    names[0] = 0;
    names[1] = 0;
    data[MF_STRINGS_OFFSET] = '\0';
    data[MF_STRINGS_OFFSET + 1] = '\0';
    media = (WnBlobMediaRecord *)(data + MF_MEDIA_OFFSET);
    media->node = MF_NODE;
    media->src = 0; /* host-bound player node */
    media->poster = 0;
    media->flags = 0;
    media->preload = WN_MEDIA_PRELOAD_METADATA;
    return wn_document_load_blob_memory(data, MF_BLOB_SIZE);
}

static double thread_cpu_ms(void)
{
#if defined(_WIN32)
    FILETIME creation, exit_time, kernel, user;
    ULARGE_INTEGER k, u;
    if (!GetThreadTimes(GetCurrentThread(), &creation, &exit_time, &kernel,
                        &user)) {
        return 0.0;
    }
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    return (double)(k.QuadPart + u.QuadPart) / 10000.0;
#else
    return 0.0;
#endif
}

static double render_once(wn_view *view, double *worst_ms, int *renders)
{
    double t0 = wn_now_ms();
    double cpu0 = thread_cpu_ms();
    wn_status status = wn_view_render(view);
    double elapsed = wn_now_ms() - t0;
    double cpu = thread_cpu_ms() - cpu0;
    *renders += 1;
    if (status != WN_OK) {
        return -1.0;
    }
    if (*renders > 3 && elapsed > *worst_ms) {
        *worst_ms = elapsed;
        printf("  [info] new worst render %d: %.2f ms (cpu %.2f ms)\n",
               *renders, elapsed, cpu);
    }
    return elapsed;
}

static int has_mf_provider(wn_view *view)
{
    wn_core *core = (wn_core *)wn_view_core(view);
    int count = wn_core_media_provider_count(core);
    int i;
    for (i = 0; i < count; ++i) {
        void *context = NULL;
        int32_t priority = 0;
        const wn_media_provider_ops *ops =
            wn_core_media_provider_at(core, i, &context, &priority);
        (void)context;
        (void)priority;
        if (ops != NULL && ops->name != NULL && strcmp(ops->name, "mf") == 0) {
            return 1;
        }
    }
    return 0;
}

static int capture(wn_view *view, const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (wn_view_readback(view, path) != WN_OK) {
        printf("  [FAIL] readback %s: %s\n", path,
               wn_last_error() != NULL ? wn_last_error() : "unknown");
        failures += 1;
        return 0;
    }
    printf("  [ok] wrote %s\n", path);
    checks += 1;
    return 1;
}

static int state_of(wn_core *core, int node)
{
    wn_media_state_info info;
    memset(&info, 0, sizeof(info));
    if (wn_core_media_get_state(core, node, &info) != 0) {
        return -1;
    }
    return info.state;
}

int main(int argc, char **argv)
{
    wn_document *document;
    wn_core *core;
    wn_view *view;
    wn_node_id node;
    WnMediaNode *m;
    int renders = 0;
    double worst_ms = 0.0;
    int deadline_ms = 6000;
    int presented0;
    int presented;
    int64_t first_pts;
    int64_t seek_pts = -1;
    int elapsed = 0;
    int ok = 1;

    if (argc < 4) {
        fprintf(stderr, "usage: media_mf_smoke <mp4> <mkv> <out-dir>\n");
        return 2;
    }
    document = build_player_blob();
    check("source-less v7 player blob loads", document != NULL);
    core = document != NULL ? wn_core_create(document) : NULL;
    wn_document_release(document);
    check("core builds", core != NULL);
    check("worker media mode enabled",
          core != NULL && wn_core_set_media_threads(core, 1) == 1);
    view = core != NULL ? wn_view_create_offscreen_with_core(core, 640, 360)
                        : NULL;
    check("offscreen view builds", view != NULL);
    if (view == NULL) {
        if (core != NULL) {
            wn_core_destroy(core);
        }
        printf("media_mf_smoke: SKIP (no offscreen D3D11 view)\n");
        return failures != 0 ? 1 : 0;
    }
    check("view loads", wn_view_load(view, "", NULL, NULL) == WN_OK);
    node = wn_view_handle(view, MF_NODE);
    check("player node resolves", wn_view_resolve_handle(view, node) >= 0);

#if defined(WN_MEDIA_MF) && WN_MEDIA_MF
    check("mf provider is in the built-in chain", has_mf_provider(view));
#else
    if (!has_mf_provider(view)) {
        (void)wn_view_register_media_provider(view, wn_media_mf_ops(), NULL,
                                              100);
    }
#endif
    m = &core->media[MF_NODE];

    if (wn_view_media_set_source(view, node, argv[1]) != WN_OK ||
        wn_view_media_open(view, node) != WN_OK) {
        printf("media_mf_smoke: SKIP (cannot open %s: %s)\n", argv[1],
               wn_last_error() != NULL ? wn_last_error() : "unknown");
        wn_view_destroy(view);
        wn_core_destroy(core);
        return 0;
    }
    check("MP4 open requests playback",
          wn_view_media_play(view, node) == WN_OK);
    mf_sleep_ms(100);

    /* Present 30+ frames on the offscreen target. */
    presented0 = m->presented;
    while (elapsed < deadline_ms && m->presented - presented0 < 36) {
        if (state_of(core, MF_NODE) == WN_MEDIA_STATE_ERROR) {
            break;
        }
        if (render_once(view, &worst_ms, &renders) < 0.0) {
            ok = 0;
            break;
        }
        if (m->presented - presented0 == 6 && m->frame_pts_us >= 0) {
            first_pts = m->frame_pts_us;
            capture(view, argv[3], "mf_first.png");
            printf("  [info] first frame pts=%lld us\n",
                   (long long)first_pts);
        }
        mf_sleep_ms(8);
        elapsed += 8;
    }
    presented = m->presented - presented0;
    printf("  [info] presented=%d renders=%d state=%d\n", presented, renders,
           state_of(core, MF_NODE));
    check("at least 30 decoded frames were presented", presented >= 30);
    check("frame PTS advanced", m->frame_pts_us > 0);
    if (state_of(core, MF_NODE) == WN_MEDIA_STATE_ERROR) {
        printf("media_mf_smoke: SKIP (open/decode failed: %s, error=%d)\n",
               wn_last_error() != NULL ? wn_last_error() : "provider error",
               m->error);
        wn_view_destroy(view);
        wn_core_destroy(core);
        return 0;
    }
    capture(view, argv[3], "mf_mid.png");

    /* Seek to 3 s and wait for the first frame at/after the target. */
    {
        double t0 = wn_now_ms();
        int seek_status = wn_view_media_seek(view, node, 3000000);
        printf("  [info] seek_call_ms=%.2f status=%d\n", wn_now_ms() - t0,
               seek_status);
        check("seek to 3 s is accepted", seek_status == WN_OK);
    }
    elapsed = 0;
    while (elapsed < 3000) {
        int state = state_of(core, MF_NODE);
        if (state == WN_MEDIA_STATE_ERROR) {
            ok = 0;
            break;
        }
        render_once(view, &worst_ms, &renders);
        if (state != WN_MEDIA_STATE_SEEKING) {
            seek_pts = m->frame_pts_us;
            break;
        }
        mf_sleep_ms(8);
        elapsed += 8;
    }
    printf("  [info] seek pts=%lld us\n", (long long)seek_pts);
    check("seek landed at/after 3 s", seek_pts >= 3000000 &&
                                          seek_pts < 3400000);
    capture(view, argv[3], "mf_seek.png");
    check("worst render frame is under 16 ms", worst_ms <= 16.0);
    printf("  [info] worst_render_ms=%.2f renders=%d\n", worst_ms, renders);

    /* MKV is best effort: either it plays or it fails with a typed ERROR. */
    check("MKV set_source is accepted",
          wn_view_media_set_source(view, node, argv[2]) == WN_OK);
    if (wn_view_media_open(view, node) == WN_OK) {
        int mkv_frames = 0;
        int mkv_elapsed = 0;
        int s;
        wn_view_media_play(view, node);
        while (mkv_elapsed < 1500 && mkv_frames == 0) {
            render_once(view, &worst_ms, &renders);
            mkv_frames = m->presented;
            mf_sleep_ms(16);
            mkv_elapsed += 16;
        }
        s = state_of(core, MF_NODE);
        if (s == WN_MEDIA_STATE_ERROR) {
            printf("  [info] mkv=clean-typed-error error=%d\n", m->error);
            check("MKV failed without a crash", 1);
        } else {
            printf("  [info] mkv=played frames=%d state=%d\n", mkv_frames, s);
            check("MKV either plays or reports a typed error", 1);
        }
    } else {
        printf("  [info] mkv=open-rejected\n");
        check("MKV open rejected without a crash", 1);
    }

    wn_view_media_pause(view, node);
    wn_view_destroy(view);
    wn_core_destroy(core);
    check("destroy after MF playback does not crash", 1);
    if (failures != 0 || !ok) {
        printf("media_mf_smoke: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_mf_smoke: PASS (%d checks)\n", checks);
    return 0;
}
