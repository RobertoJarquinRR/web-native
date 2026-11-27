# Media thumbnails after E5a

> **Status:** not implemented. The gallery currently shows sidecar posters only;
> there is no frame extraction or thumbnail cache. This document defines the
> engine and app contract for E5a.2.

## Why there are no thumbnails today

- `IPreviewProvider` in the app is a **sidecar** lookup: `preview.*`, then the
  season parent. It deliberately has no decoder.
- The engine exposes a **session** (`<video>` node) but no one-shot snapshot.
  Opening a hidden video node per card would create a full session, decode
  continuously and compete with the visible player; that is not a thumbnail
  path.
- A grid without `poster.*`/`folder.*`/`cover.*` therefore falls back to the
  neutral placeholder. That is data, not a rendering bug.
- Thumbnails are **images**, so an `<img>`/image node is the correct surface.
  The "no image-node video" rule only forbids faking video playback; it does
  not forbid a frame extracted to a PNG.

## E5a.2 — engine snapshot API

Add a bounded, one-shot frame extraction path that reuses the Media Foundation
provider without creating a playback session:

```c
/* Additive ABI 8. Returns a single RGBA8/BGRA8 frame and its size.
 * The caller releases the lease exactly once. */
WN_API wn_status wn_media_snapshot_file(
    const char *path_utf8,
    int64_t position_us,
    int32_t max_width,
    int32_t max_height,
    wn_video_frame *out_frame);
```

Semantics:

- Local files only; same path rules as `<video>` (no `://`).
- Opens a temporary SourceReader, seeks to the nearest keyframe at/before the
  target, decodes until `pts >= target` (or uses the first frame if the target
  is past EOF).
- Scales to fit within `max_width × max_height` preserving aspect ratio, or
  returns the native frame and lets the caller scale. Pick one and document it;
  the app wants a small box (for example 320×180).
- Returns `WN_MEDIA_UNSUPPORTED_*` for containers/codecs MF cannot handle; no
  crash and no fake frame.
- No audio, no UI, no session, no continuous clock.
- No PNG encoder in the core. The app writes PNG/JPEG through WIC; the engine
  returns pixels + stride + dimensions + color/PTS.
- No blob change. ABI stays 8 if the function is additive; if the return shape
  changes an existing struct, bump deliberately.

Optional optimization: reuse the E5a.1 hardware/software decode settings so a
snapshot of a 1080p H.264 takes one keyframe + a few frames, not a full
session.

## App integration

1. `ThumbnailService` implements `IPreviewProvider` over
   `wn_media_snapshot_file`.
2. Cache key: normalized path + file size + last-write time + rounded position
   + box. Store under
   `%LOCALAPPDATA%\WebNativeGallery\cache\thumbs\<hash>.png`.
3. Generate lazily on a bounded background queue (one or two workers), never on
   the UI thread; show the placeholder until the PNG exists.
4. Position: 10% of duration, clamped to 30–120 s; for episodes, the same rule
   on the episode file. Do not use the first black frame.
5. Series cards use the first episode with a successful thumbnail.
6. If extraction fails, cache a negative result for the session and keep the
   placeholder. Never generate a fake image.
7. Invalidate on path/size/mtime change; a rescan can enqueue regeneration.

## Tests

- Snapshot of `bench-1080p.mp4` at 5 s: dimensions, non-blank pixels, PTS, and
  a different frame at 2 s.
- 720p fixture and the 640×360 `media_test` fixture.
- Unsupported/corrupt path returns a typed error, no crash.
- App: cache key stability, cache hit/miss, placeholder on failure, series
  first-episode selection, background queue does not block the UI.
- Real screenshot: library with generated thumbnails, no sidecars present.

## Limits

- Media Foundation coverage only (MP4/MOV H.264; HEVC/MKV depend on Windows).
- FFmpeg snapshots wait for the optional provider.
- Snapshot extraction is one keyframe + decode; it is not free. Cache is
  mandatory for a grid.
- No sprite sheets, no hover scrubbing, no audio waveforms in this phase.

## Estimate

With the E5a.1 decode path in place: **1–2 agent days** for the engine snapshot
plus tests, and **1–2 days** for the app cache/provider integration.
