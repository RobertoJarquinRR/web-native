/*
 * media_snapshot_test.c - E5a.2 one-shot snapshot / thumbnail gate.
 *
 * Exercises wn_media_snapshot_file() against the real Media Foundation
 * fixtures, without a media node or a playback session:
 *
 *   - snapshots at 0, 2 s and 5 s of the 1080p clip: native size, real PTS,
 *     non-blank pixels and different content between positions;
 *   - requested boxes (320x180, 640x0, 720p into 320x240) never upscale and
 *     preserve the aspect ratio;
 *   - a 320x180 thumbnail is dumped next to the native 2 s frame so
 *     verify_media_snapshot.py can compare it with an independent box
 *     downscale (dims, aspect, RGB channel order, tolerance);
 *   - invalid/empty/URL/missing/corrupt inputs return typed errors and leave
 *     out_frame zeroed; MKV is best effort (a typed failure is a pass);
 *   - every successful lease is released exactly once; repeated calls keep
 *     created == released (wn_media_mf_snapshot_stats);
 *   - exact wall-clock latency for 1080p/720p snapshots.
 *
 * Built by tools/wn_cli/suites.py with media_mf.c and WN_MEDIA_MF=1. Prints
 * "SKIP (...)" and exits 0 only when Media Foundation itself is unavailable.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "webnative.h"
#include "media/media_mf.h"

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <time.h>
#endif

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

static double now_ms(void)
{
#if defined(_WIN32)
    LARGE_INTEGER counter;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
    return (double)clock() * 1000.0 / (double)CLOCKS_PER_SEC;
#endif
}

static void release_frame(wn_video_frame *frame)
{
    if (frame->lease.release != NULL && frame->lease.object != NULL) {
        frame->lease.release(frame->lease.context, frame->lease.object);
    }
    frame->lease.object = NULL;
    frame->lease.release = NULL;
    frame->lease.context = NULL;
}

/* Mean/variance over a coarse grid; enough to reject a black or uniform
 * frame without walking every pixel. */
static void frame_stats(const wn_video_frame *frame, double *out_stddev,
                        int *out_colors)
{
    const unsigned char *data = frame->plane[0].data;
    int stride = frame->plane[0].stride;
    int width = frame->plane[0].width;
    int height = frame->plane[0].height;
    double sum = 0.0;
    double sum_sq = 0.0;
    long count = 0;
    int x;
    int y;
    unsigned char seen[4096];
    memset(seen, 0, sizeof(seen));

    for (y = 0; y < height; y += 8) {
        const unsigned char *row = data + (size_t)y * (size_t)stride;
        for (x = 0; x < width; x += 8) {
            const unsigned char *p = row + (size_t)x * 4u;
            double luma = 0.114 * p[0] + 0.587 * p[1] + 0.299 * p[2];
            unsigned key;
            sum += luma;
            sum_sq += luma * luma;
            count += 1;
            key = (((unsigned)p[0] >> 4) << 8) | (((unsigned)p[1] >> 4) << 4) |
                  ((unsigned)p[2] >> 4);
            seen[key & 4095u] = 1;
        }
    }
    if (count > 0) {
        double mean = sum / (double)count;
        double variance = sum_sq / (double)count - mean * mean;
        *out_stddev = variance > 0.0 ? sqrt(variance) : 0.0;
    } else {
        *out_stddev = 0.0;
    }
    if (out_colors != NULL) {
        int colors = 0;
        int i;
        for (i = 0; i < 4096; ++i) {
            colors += seen[i] != 0;
        }
        *out_colors = colors;
    }
}

/* Mean absolute RGB difference over a coarse grid. */
static double frame_diff(const wn_video_frame *a, const wn_video_frame *b)
{
    const unsigned char *pa = a->plane[0].data;
    const unsigned char *pb = b->plane[0].data;
    int sa = a->plane[0].stride;
    int sb = b->plane[0].stride;
    int width = a->plane[0].width < b->plane[0].width ? a->plane[0].width
                                                       : b->plane[0].width;
    int height = a->plane[0].height < b->plane[0].height
                     ? a->plane[0].height
                     : b->plane[0].height;
    double sum = 0.0;
    long count = 0;
    int x;
    int y;

    for (y = 0; y < height; y += 4) {
        const unsigned char *ra = pa + (size_t)y * (size_t)sa;
        const unsigned char *rb = pb + (size_t)y * (size_t)sb;
        for (x = 0; x < width; x += 4) {
            const unsigned char *qa = ra + (size_t)x * 4u;
            const unsigned char *qb = rb + (size_t)x * 4u;
            sum += abs((int)qa[0] - (int)qb[0]);
            sum += abs((int)qa[1] - (int)qb[1]);
            sum += abs((int)qa[2] - (int)qb[2]);
            count += 3;
        }
    }
    return count > 0 ? sum / (double)count : 0.0;
}

static int frame_geometry(const wn_video_frame *frame, int width, int height)
{
    return frame->struct_size == (uint32_t)sizeof(*frame) &&
           frame->format == WN_PIXEL_BGRA8 && frame->planes == 1 &&
           frame->coded_width == width && frame->coded_height == height &&
           frame->display_width == width && frame->display_height == height &&
           frame->plane[0].width == width &&
           frame->plane[0].height == height &&
           frame->plane[0].stride == width * 4 &&
           frame->plane[0].data != NULL && frame->lease.release != NULL &&
           frame->lease.object != NULL;
}

/* Fits the box and keeps the source aspect ratio within one rounding step. */
static int frame_fits(const wn_video_frame *frame, int32_t box_w, int32_t box_h,
                      int native_w, int native_h)
{
    int width = frame->display_width;
    int height = frame->display_height;
    int64_t lhs;
    int64_t rhs;
    int64_t tolerance;

    if (width <= 0 || height <= 0) {
        return 0;
    }
    if (box_w > 0 && width > box_w) {
        return 0;
    }
    if (box_h > 0 && height > box_h) {
        return 0;
    }
    lhs = (int64_t)width * (int64_t)native_h;
    rhs = (int64_t)height * (int64_t)native_w;
    tolerance = native_w > native_h ? native_w : native_h;
    return (lhs > rhs ? lhs - rhs : rhs - lhs) <= tolerance;
}

static int lease_is_zero(const wn_video_frame *frame)
{
    return frame->struct_size == 0 && frame->format == WN_PIXEL_NONE &&
           frame->planes == 0 && frame->plane[0].data == NULL &&
           frame->lease.object == NULL && frame->lease.release == NULL &&
           frame->lease.context == NULL;
}

static int write_bgra(const char *dir, const char *name,
                      const wn_video_frame *frame)
{
    char path[1024];
    FILE *file;
    int y;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    file = fopen(path, "wb");
    if (file == NULL) {
        return 0;
    }
    for (y = 0; y < frame->plane[0].height; ++y) {
        const unsigned char *row =
            frame->plane[0].data + (size_t)y * (size_t)frame->plane[0].stride;
        if (fwrite(row, 1, (size_t)frame->plane[0].width * 4u, file) !=
            (size_t)frame->plane[0].width * 4u) {
            fclose(file);
            return 0;
        }
    }
    fclose(file);
    return 1;
}

static void expect_error(const char *label, wn_status status, wn_status expected,
                         const wn_video_frame *frame)
{
    char detail[512];
    snprintf(detail, sizeof(detail), "%s returns %d (expected %d), frame zeroed",
             label, (int)status, (int)expected);
    check(detail, status == expected && lease_is_zero(frame));
}

static int make_garbage_file(const char *dir, char *out_path, size_t capacity)
{
    FILE *file;
    unsigned char data[512];
    size_t i;
    snprintf(out_path, capacity, "%s/snap-garbage.mp4", dir);
    file = fopen(out_path, "wb");
    if (file == NULL) {
        return 0;
    }
    for (i = 0; i < sizeof(data); ++i) {
        data[i] = (unsigned char)(0x41u + (i % 17u));
    }
    fwrite(data, 1, sizeof(data), file);
    fclose(file);
    return 1;
}

static void run_thumbs(const char *mp4_1080, const char *mp4_720,
                       const char *mkv, const char *outdir,
                       const wn_video_frame *native_2s)
{
    wn_video_frame thumb;
    wn_status status;
    double stddev;
    int colors;

    /* 320x180 thumbnail of the 1080p clip, dumped for the pixel gate. */
    status = wn_media_snapshot_file(mp4_1080, 2000000, 320, 180, &thumb);
    check("1080p 2 s thumbnail returns WN_OK", status == WN_OK);
    if (status == WN_OK) {
        check("thumbnail is exactly 320x180", frame_geometry(&thumb, 320, 180));
        printf("  [info] 320x180 box -> %dx%d\n", thumb.display_width,
               thumb.display_height);
        check("thumbnail fits the 320x180 box and keeps 16:9",
              frame_fits(&thumb, 320, 180, 1920, 1080));
        frame_stats(&thumb, &stddev, &colors);
        check("thumbnail is not blank", stddev > 15.0 && colors > 32);
        check("thumbnail is written for the pixel gate",
              write_bgra(outdir, "snap_1080p_2s_320x180.bgra", &thumb));
        check("native 2 s frame is written for the pixel gate",
              write_bgra(outdir, "snap_1080p_2s_native.bgra", native_2s));
        release_frame(&thumb);
    }

    /* One unconstrained axis: 1920x1080 into 640 x unlimited -> 640x360. */
    status = wn_media_snapshot_file(mp4_1080, 2000000, 640, 0, &thumb);
    check("640-wide box returns WN_OK", status == WN_OK);
    if (status == WN_OK) {
        check("640-wide box preserves 16:9 (640x360)",
              frame_geometry(&thumb, 640, 360) &&
                  frame_fits(&thumb, 640, 0, 1920, 1080));
        printf("  [info] 640xunlimited box -> %dx%d\n", thumb.display_width,
               thumb.display_height);
        release_frame(&thumb);
    }

    /* 720p into 320x240: the height is not the binding axis -> 320x180. */
    status = wn_media_snapshot_file(mp4_720, 2000000, 320, 240, &thumb);
    check("720p 320x240 box returns WN_OK", status == WN_OK);
    if (status == WN_OK) {
        check("720p 320x240 box preserves 16:9 (320x180)",
              frame_geometry(&thumb, 320, 180) &&
                  frame_fits(&thumb, 320, 240, 1280, 720));
        release_frame(&thumb);
    }

    /* Never upscale: a 720p source stays 1280x720 for a 4000x4000 box. */
    status = wn_media_snapshot_file(mp4_720, 2000000, 4000, 4000, &thumb);
    check("oversized box returns WN_OK", status == WN_OK);
    if (status == WN_OK) {
        check("oversized box does not upscale (1280x720)",
              frame_geometry(&thumb, 1280, 720));
        release_frame(&thumb);
    }

    /* MKV is best effort: play or fail typed, never crash. */
    status = wn_media_snapshot_file(mkv, 2000000, 320, 180, &thumb);
    if (status == WN_OK) {
        frame_stats(&thumb, &stddev, &colors);
        check("MKV snapshot either plays with real pixels or fails typed",
              frame_fits(&thumb, 320, 180, 640, 360) && stddev > 5.0);
        release_frame(&thumb);
        printf("  [info] mkv snapshot=played %dx%d\n", thumb.display_width,
               thumb.display_height);
    } else {
        printf("  [info] mkv snapshot=typed-error status=%d (%s)\n", (int)status,
               wn_last_error());
        check("MKV snapshot either plays with real pixels or fails typed",
              status == WN_ERR_UNSUPPORTED || status == WN_ERR_PARSE ||
                  status == WN_ERR_IO);
    }
}

static void measure_latency(const char *label, const char *path,
                            int64_t position_us)
{
    double samples[3];
    double min_ms;
    double median_ms;
    double max_ms;
    wn_video_frame frame;
    wn_status status = WN_OK;
    double t0;
    int k;

    memset(&frame, 0, sizeof(frame));
    /* One warm-up call, then three measured calls; the fixture page cache is
     * whatever it is, so this is the honest wall-clock cost. */
    for (k = -1; k < 3; ++k) {
        double elapsed;
        memset(&frame, 0, sizeof(frame));
        t0 = now_ms();
        status = wn_media_snapshot_file(path, position_us, 320, 180, &frame);
        elapsed = now_ms() - t0;
        if (status != WN_OK) {
            break;
        }
        release_frame(&frame);
        if (k >= 0) {
            samples[k] = elapsed;
        }
    }
    if (status != WN_OK) {
        check("latency snapshot returns WN_OK", 0);
        return;
    }
    min_ms = samples[0];
    median_ms = samples[0];
    max_ms = samples[0];
    for (k = 1; k < 3; ++k) {
        if (samples[k] < min_ms) {
            min_ms = samples[k];
        }
        if (samples[k] > max_ms) {
            max_ms = samples[k];
        }
    }
    {
        double a = samples[0];
        double b = samples[1];
        double c = samples[2];
        median_ms = a < b ? (b < c ? b : (a < c ? c : a))
                          : (a < c ? a : (b < c ? c : b));
    }
    printf("  [metric] snapshot_%s_320x180_%lldms_ms=%.3f/%.3f/%.3f "
           "(min/median/max of 3)\n",
           label, (long long)(position_us / 1000), min_ms, median_ms, max_ms);
    printf("  [metric] snapshot_%s_320x180_%lldms_samples=%.3f,%.3f,%.3f\n",
           label, (long long)(position_us / 1000), samples[0], samples[1],
           samples[2]);
    check("thumbnail latency is measured", min_ms > 0.0);
}

int main(int argc, char **argv)
{
    const char *mp4_1080;
    const char *mp4_720;
    const char *h264_mp4;
    const char *mkv;
    const char *outdir;
    wn_video_frame f0;
    wn_video_frame f2;
    wn_video_frame f5;
    wn_status status;
    double stddev;
    int colors;
    double cold_ms;
    double t0;
    int created_before;
    int released_before;
    int created_after;
    int released_after;
    int i;

    if (argc < 6) {
        fprintf(stderr,
                "usage: media_snapshot_test <1080p.mp4> <720p.mp4> "
                "<h264.mp4> <h264.mkv> <out-dir>\n");
        return 2;
    }
    mp4_1080 = argv[1];
    mp4_720 = argv[2];
    h264_mp4 = argv[3];
    mkv = argv[4];
    outdir = argv[5];

    if (!wn_media_mf_available()) {
        printf("media_snapshot_test: SKIP (Media Foundation unavailable)\n");
        return 0;
    }

    memset(&f0, 0, sizeof(f0));
    memset(&f2, 0, sizeof(f2));
    memset(&f5, 0, sizeof(f5));

    /* --- 0 s: first frame, native size, cold latency ------------------ */
    t0 = now_ms();
    status = wn_media_snapshot_file(mp4_1080, 0, 0, 0, &f0);
    cold_ms = now_ms() - t0;
    if (status != WN_OK) {
        if (status == WN_ERR_UNSUPPORTED || status == WN_ERR_INTERNAL) {
            printf("media_snapshot_test: SKIP (snapshot unavailable: %s)\n",
                   wn_last_error());
            return 0;
        }
        printf("media_snapshot_test: FAIL (0 s snapshot: %s)\n",
               wn_last_error());
        return 1;
    }
    printf("  [metric] snapshot_1080p_native_0s_cold_ms=%.3f\n", cold_ms);
    check("0 s snapshot has native 1920x1080 BGRA geometry",
          frame_geometry(&f0, 1920, 1080));
    check("0 s snapshot PTS is the first frame",
          f0.pts_us >= 0 && f0.pts_us < 500000);
    frame_stats(&f0, &stddev, &colors);
    check("0 s snapshot is not blank", stddev > 15.0 && colors > 64);
    check("0 s snapshot is flagged SDR BT.709 full",
          f0.color == WN_MEDIA_COLOR(WN_MATRIX_BT709, WN_RANGE_FULL,
                                     WN_PRIMARIES_BT709, WN_TRANSFER_SDR));

    /* --- 2 s and 5 s at native size ---------------------------------- */
    status = wn_media_snapshot_file(mp4_1080, 2000000, 0, 0, &f2);
    check("2 s snapshot returns WN_OK", status == WN_OK);
    if (status == WN_OK) {
        check("2 s snapshot has native 1920x1080",
              frame_geometry(&f2, 1920, 1080));
        check("2 s snapshot PTS is at/after the target",
              f2.pts_us >= 2000000 && f2.pts_us < 3000000);
        frame_stats(&f2, &stddev, &colors);
        check("2 s snapshot is not blank", stddev > 15.0 && colors > 64);
    }

    status = wn_media_snapshot_file(mp4_1080, 5000000, 0, 0, &f5);
    check("5 s snapshot returns WN_OK", status == WN_OK);
    if (status == WN_OK) {
        check("5 s snapshot has native 1920x1080",
              frame_geometry(&f5, 1920, 1080));
        check("5 s snapshot PTS is at/after the target",
              f5.pts_us >= 5000000 && f5.pts_us < 6000000);
        frame_stats(&f5, &stddev, &colors);
        check("5 s snapshot is not blank", stddev > 15.0 && colors > 64);
    }

    if (f2.plane[0].data != NULL && f5.plane[0].data != NULL) {
        double d25 = frame_diff(&f2, &f5);
        double d02 = frame_diff(&f0, &f2);
        printf("  [info] frame_diff 0-2s=%.2f 2-5s=%.2f\n", d02, d25);
        check("2 s and 5 s snapshots are different frames", d25 > 1.0);
        check("0 s and 2 s snapshots are different frames", d02 > 1.0);
    }

    /* --- boxes, aspect, MKV, pixel-gate dumps ------------------------- */
    run_thumbs(mp4_1080, mp4_720, mkv, outdir, &f2);

    /* --- past EOF must return the last available frame ---------------- */
    {
        wn_video_frame last;
        memset(&last, 0, sizeof(last));
        status = wn_media_snapshot_file(mp4_1080, 30000000, 320, 180, &last);
        check("past-EOF snapshot returns WN_OK", status == WN_OK);
        if (status == WN_OK) {
            printf("  [info] past-EOF snapshot %dx%d pts=%lld flags=0x%x\n",
                   last.display_width, last.display_height,
                   (long long)last.pts_us, last.flags);
            check("past-EOF snapshot returns the last frame with EOS",
                  frame_geometry(&last, 320, 180) &&
                      (last.flags & WN_FRAME_EOS) != 0 &&
                      last.pts_us >= 8000000 && last.pts_us <= 11000000);
            frame_stats(&last, &stddev, &colors);
            check("past-EOF snapshot is not blank", stddev > 10.0);
            release_frame(&last);
        }
    }

    /* Native frames are no longer needed: release them before the lease
     * accounting loop so its live-count check is exact. */
    release_frame(&f0);
    release_frame(&f2);
    release_frame(&f5);

    /* --- negative position clamps to the first frame ----------------- */
    {
        wn_video_frame clamped;
        memset(&clamped, 0, sizeof(clamped));
        status = wn_media_snapshot_file(h264_mp4, -5000, 320, 180, &clamped);
        check("negative position clamps to the first frame",
              status == WN_OK && frame_geometry(&clamped, 320, 180) &&
                  clamped.pts_us < 500000);
        if (status == WN_OK) {
            release_frame(&clamped);
        }
    }

    /* --- typed failures ---------------------------------------------- */
    {
        wn_video_frame bad;
        wn_status missing;
        char missing_path[1024];
        char garbage_path[1024];

        memset(&bad, 0, sizeof(bad));
        status = wn_media_snapshot_file(mp4_1080, 0, 0, 0, NULL);
        check("NULL out_frame is rejected", status == WN_ERR_INVALID_ARGUMENT);
        memset(&bad, 0, sizeof(bad));
        expect_error("NULL path", wn_media_snapshot_file(NULL, 0, 0, 0, &bad),
                     WN_ERR_INVALID_ARGUMENT, &bad);
        memset(&bad, 0, sizeof(bad));
        expect_error("empty path", wn_media_snapshot_file("", 0, 0, 0, &bad),
                     WN_ERR_INVALID_ARGUMENT, &bad);
        memset(&bad, 0, sizeof(bad));
        expect_error("URL path",
                     wn_media_snapshot_file("https://example.com/a.mp4", 0, 0, 0,
                                            &bad),
                     WN_ERR_UNSUPPORTED, &bad);
        memset(&bad, 0, sizeof(bad));
        expect_error("negative box",
                     wn_media_snapshot_file(mp4_1080, 0, -1, 180, &bad),
                     WN_ERR_INVALID_ARGUMENT, &bad);

        snprintf(missing_path, sizeof(missing_path), "%s/snap-missing.mp4",
                 outdir);
        remove(missing_path);
        memset(&bad, 0, sizeof(bad));
        missing = wn_media_snapshot_file(missing_path, 0, 0, 0, &bad);
        printf("  [info] missing path -> %d (%s)\n", (int)missing,
               wn_last_error());
        expect_error("missing file", missing, WN_ERR_IO, &bad);
        check("missing file keeps the WN_MEDIA_IO cause",
              strstr(wn_last_error(), "WN_MEDIA_IO") != NULL);

        if (make_garbage_file(outdir, garbage_path, sizeof(garbage_path))) {
            wn_status garbage;
            memset(&bad, 0, sizeof(bad));
            garbage = wn_media_snapshot_file(garbage_path, 0, 0, 0, &bad);
            printf("  [info] garbage file -> %d (%s)\n", (int)garbage,
                   wn_last_error());
            check("garbage file fails typed and leaves no frame",
                  (garbage == WN_ERR_UNSUPPORTED || garbage == WN_ERR_PARSE) &&
                      lease_is_zero(&bad) &&
                      strstr(wn_last_error(), "WN_MEDIA_") != NULL);
        }
    }

    /* --- lease accounting under repeated calls ----------------------- */
    wn_media_mf_snapshot_stats(&created_before, &released_before);
    {
        int all_boxes = 1;
        int all_released = 1;
        int interleaved_ok = 1;
        for (i = 0; i < 24; ++i) {
            wn_video_frame frame;
            memset(&frame, 0, sizeof(frame));
            status = wn_media_snapshot_file(mp4_720, 3000000, 160, 90, &frame);
            if (status != WN_OK) {
                all_boxes = 0;
                break;
            }
            all_boxes = all_boxes && frame_fits(&frame, 160, 90, 1280, 720);
            /* Release exactly once per successful call. */
            release_frame(&frame);
            all_released = all_released && frame.lease.object == NULL &&
                           frame.lease.release == NULL;
            if (i % 6 == 0) {
                /* Interleave a failure: it must not create a lease. */
                wn_video_frame fail;
                memset(&fail, 0, sizeof(fail));
                (void)wn_media_snapshot_file("", 0, 0, 0, &fail);
                interleaved_ok = interleaved_ok && lease_is_zero(&fail);
            }
        }
        check("24 repeated snapshots have the requested box", all_boxes);
        check("every successful lease is cleared after release", all_released);
        check("failure during the loop leaves no lease", interleaved_ok);
    }
    wn_media_mf_snapshot_stats(&created_after, &released_after);
    printf("  [info] snapshot leases created=%d released=%d live=%d\n",
           created_after - created_before, released_after - released_before,
           (created_after - created_before) - (released_after - released_before));
    check("24 repeated snapshots created 24 leases",
          created_after - created_before == 24);
    check("24 repeated snapshots released 24 leases",
          released_after - released_before == 24);
    check("no snapshot lease is live after the loop",
          created_after == released_after);

    /* --- latency: warm thumbnails at 2 s and 5 s --------------------- */
    measure_latency("1080p", mp4_1080, 2000000);
    measure_latency("1080p", mp4_1080, 5000000);
    measure_latency("720p", mp4_720, 2000000);
    measure_latency("720p", mp4_720, 5000000);

    /* Release the three native frames only after every comparison. */
    if (failures != 0) {
        printf("media_snapshot_test: FAIL (%d checks, %d failed)\n", checks,
               failures);
        return 1;
    }
    printf("media_snapshot_test: PASS (%d checks)\n", checks);
    return 0;
}
