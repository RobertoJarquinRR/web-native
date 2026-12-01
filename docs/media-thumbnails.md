# Media thumbnails after E5a

> **Status: E5a.2 engine snapshot DONE.** `wn_media_snapshot_file()` extracts one
> BGRA8 frame from a local file without a media node, a playback session, a
> worker or a clock. The host side (service, PNG/WIC cache and background
> queue) is still pending; the contract below is unchanged and lives in the
> host.

## Why there were no thumbnails before E5a.2

- `IPreviewProvider` in the app is a **sidecar** lookup: `preview.*`, then the
  season parent. It deliberately has no decoder.
- The engine exposed a **session** (`<video>` node) but no one-shot snapshot.
  Opening a hidden video node per card would create a full session, decode
  continuously and compete with the visible player; that is not a thumbnail
  path.
- A grid without `poster.*`/`folder.*`/`cover.*` therefore falls back to the
  neutral placeholder. That is data, not a rendering bug.
- Thumbnails are **images**, so an `<img>`/image node is the correct surface.
  The "no image-node video" rule only forbids faking video playback; it does
  not forbid a frame extracted to a PNG.

## E5a.2 — engine snapshot API (implemented)

```c
/* Additive in ABI 8. Returns one BGRA8 frame; the caller releases the lease
 * exactly once. Declared in include/webnative.h because it returns wn_status. */
WN_API wn_status wn_media_snapshot_file(
    const char *path_utf8,
    int64_t position_us,
    int32_t max_width,
    int32_t max_height,
    wn_video_frame *out_frame);
```

Implementation: `src/runtime/media/media_core.c` (public wrapper, argument
rules and `wn_status` mapping) on top of `wn_media_mf_snapshot_file()` in
`src/runtime/media/mf/snapshot.c`. The provider vtable, `wn_media_provider_ops`,
`WN_MEDIA_ABI_VERSION` and the blob format are untouched.

### Semantics

- **Local files only**, same path rules as `<video>`: `NULL`/empty is
  `WN_ERR_INVALID_ARGUMENT`; a path containing `://` is `WN_ERR_UNSUPPORTED`.
- `position_us <= 0`: the first decoded frame (normally the keyframe at 0).
  Positive: `SetCurrentPosition` goes to the nearest keyframe **at or before**
  the target and the reader decodes until `pts_us >= position_us`. Past EOF
  seeks one second before the end and returns the last decodable frame with
  `WN_FRAME_EOS`. `pts_us` in the result is the real sample timestamp.
- **Scaling**: output fits inside `max_width × max_height` preserving the
  aspect ratio. `0` means "no limit on that axis"; both `0` means native.
  Snapshots never upscale: when the box is at least the source size, native
  size is returned. `coded_*` and `display_*` both carry the output size.
- **Frame**: BGRA8, one top-down plane, stride `width * 4`, alpha forced to
  255, BT.709/full/SDR color, `struct_size` set, `rotation_deg = 0`. The single
  lease owns a heap buffer; release it exactly once from any thread with
  `out_frame->lease.release(out_frame->lease.context,
  out_frame->lease.object)`. On error `out_frame` is zeroed and no lease exists.
- **Errors**: missing/unreadable file → `WN_ERR_IO`; container/codec MF cannot
  open → `WN_ERR_UNSUPPORTED`; opened but no decodable frame → `WN_ERR_PARSE`;
  allocation → `WN_ERR_OUT_OF_MEMORY`. `wn_last_error()` keeps the precise
  cause (`WN_MEDIA_IO`, `WN_MEDIA_UNSUPPORTED_CONTAINER`,
  `WN_MEDIA_UNSUPPORTED_CODEC`, `WN_MEDIA_CORRUPT`), because the public return
  type is `wn_status`. Negative `position_us` clamps to 0; negative boxes are
  `WN_ERR_INVALID_ARGUMENT`.
- No audio, subtitles, session, clock, PNG encoder, FFmpeg, NV12/YUV, HDR or
  wgpu. One call pays `MFStartup`/`MFShutdown` and COM init/uninit on the
  caller's thread, so it is safe on a background thumbnail worker.

### Media Foundation path

1. `MFCreateSourceReaderFromURL` with
   `MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING` (the legacy
   `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING` is mutually exclusive with it),
   hardware transforms/DXVA first. Any failure is retried once in software
   (`MF_SOURCE_READER_DISABLE_DXVA`); `WN_MEDIA_MF_SOFTWARE=1` forces software.
2. Deselect all streams, select `MF_SOURCE_READER_FIRST_VIDEO_STREAM`, read
   duration and native size from the native media type.
3. Propose RGB32 (ARGB32 fallback) with `MF_MT_FRAME_SIZE` equal to the
   requested box. The advanced video processor honors it; if it does not, the
   provider negotiates native RGB32 and downscales only the final frame in C.
4. `SetCurrentPosition` (100 ns units), then `ReadSample` in a bounded loop
   (100000 samples maximum, a guard against malformed timelines). The previous
   sample is retained so EOS can return the last frame.
5. Lock the sample buffer and copy/scale to a fresh BGRA8 allocation. The RGB32
   surface may be macroblock-aligned (1080 → 1088 rows), so native snapshots
   crop to the container's display size; a video-processor output is already
   the visible frame. Negative (bottom-up) strides are handled like the
   playback path's `mf_convert`.

The C fallback is a box (area-average) filter over the source rectangle of each
destination pixel; it is only used when the video processor refuses
`MF_MT_FRAME_SIZE`. It is also the reference used by the pixel gate.

### Measured (Windows 11, Intel HD Graphics, D3D11 offscreen host, O2)

Fixtures: `bench-1080p.mp4` (1920×1080, 30 fps, 10 s) and
`bench-720p.mp4` (1280×720, 30 fps, 10 s). Wall clock around the public call,
3 measured calls after one warm-up; the page cache is whatever the run left.

| Snapshot | min / median / max (ms) |
|---|---|
| 1080p native at 0 s, first call (cold: MFStartup + open + first frame) | 220.8 |
| 1080p → 320×180 at 2 s | 434.2 / 441.8 / 453.9 |
| 1080p → 320×180 at 5 s | 955.9 / 962.6 / 1062.6 |
| 720p → 320×180 at 2 s | 185.7 / 190.4 / 194.6 |
| 720p → 320×180 at 5 s | 434.8 / 435.8 / 436.6 |

These fixtures have keyframes only at 0 and ~8.33 s, so the cost is dominated
by decoding from the keyframe, not by the scale: 2 s ≈ 0.44 s and 5 s ≈ 0.96 s
for 1080p is the same linear decode cost a playback seek pays. A normal movie
with a 2–10 s GOP will be much cheaper. This is exactly why the thumbnail cache
below is mandatory for a grid.

Pixels (1080p at 2 s, 320×180): 1920×1080 native → 320×180, 4253 distinct
colors, alpha 255 everywhere; mean absolute RGB difference against an
independent PIL box downscale **3.14/255**; **93.1 %** of pixels within 32 per
channel; correct BGRA→RGBA order is closer than a channel-swapped reference
(3.14 vs 113.49). Frame content at 0 s, 2 s and 5 s differs (mean abs diff
3.97 and 5.06), so the positions return real different frames, not the first
frame repeated.

### Tests

`src/runtime/tests/media/media_snapshot_test.c` (49 checks) and
`verify_media_snapshot.py` (8 checks), run by the `media` suite:

- snapshots at 0, 2 s and 5 s of the 1080p clip: native size, real PTS, not
  blank, different frames;
- boxes 320×180, 640×unlimited, 720p into 320×240 and an oversized 4000×4000
  box: exact output geometry, aspect preserved, never upscales;
- 320×180 dump compared with the box reference (tolerance above);
- test-h264-aac.mp4 and test-h264-aac.mkv (MKV is best effort: it plays today
  on this Windows build, a typed failure would also pass);
- past EOF returns the last frame with `WN_FRAME_EOS`; negative position
  clamps to the first frame;
- typed failures: `NULL`/empty/URL/missing/garbage/negative box, all leaving
  `out_frame` zeroed, plus `wn_last_error()` carrying `WN_MEDIA_*`;
- 24 repeated calls: 24 leases created, 24 released, 0 live; a failure
  interleaved in the loop creates no lease;
- exact latency for 1080p/720p at 2 s and 5 s;
- the existing unit/media/fidelity/ABI/blob/dump suites still pass.

## App integration (still pending, unchanged contract)

1. `ThumbnailService` implements `IPreviewProvider` over
   `wn_media_snapshot_file`.
2. Cache key: normalized path + file size + last-write time + rounded position
   + box. Store under
   a cache directory owned by the host (path and policy are host decisions).
3. Generate lazily on a bounded background queue (one or two workers), never on
   the UI thread; show the placeholder until the PNG exists.
4. Position: 10% of duration, clamped to 30–120 s; for episodes, the same rule
   on the episode file. Do not use the first black frame.
5. Series cards use the first episode with a successful thumbnail.
6. If extraction fails, cache a negative result for the session and keep the
   placeholder. Never generate a fake image.
7. Invalidate on path/size/mtime change; a rescan can enqueue regeneration.
8. The engine returns pixels, not a file: write PNG/JPEG through WIC. Release
   the lease immediately after the WIC write, never hold it in the cache.

## Limits

- Media Foundation coverage only (MP4/MOV H.264; HEVC/MKV depend on Windows).
- No rotation metadata application (same as playback; E5c) and no HDR
  tonemapping. Native snapshots use the container's display size; when the
  video processor scales, it owns pixel-aspect handling.
- FFmpeg snapshots wait for the optional provider.
- Snapshot extraction is one keyframe + decode; it is not free. Cache is
  mandatory for a grid. The call is synchronous on the caller's thread: one
  thumbnail at a time per worker, never on the UI thread.
- No sprite sheets, no hover scrubbing, no audio waveforms, no PNG encoder in
  the core.
