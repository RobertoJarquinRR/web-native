# Media roadmap after E4

> **Status:** E3a (video element, blob v7, media ABI), E4 (inline session, media_test, RGBA sink), E5a (worker + Media Foundation H.264), E5a1 (texture ring, BGRA, pooled decode, metrics), E5a.2 (one-shot snapshot), E5b (WASAPI shared audio, resampler, audio master clock, device change), E5c (NV12/P010 planes, YUV shaders, D3D11VA import, rotation), E7a (SRT/WebVTT parser, cue index and lookup) and E8a (native video controls) are implemented. This document is the execution plan for the remaining media work.
> `docs/media-v1.md` remains the contract; this file only sequences it. The
> current file tree is in [`modules.md`](modules.md).
>
> **Rule:** a wave is done only with build, tests, real evidence (frame PNG or
> app screenshot), and review. "Compiles" is not done. No fake playback.

## 1. Baseline today

| Area | State |
|---|---|
| `<video>` element | kind 6, optional media section, source-less host-bound nodes |
| Blob | v10, single reader (v9/v8/v7 rejected); the `media` section is unchanged |
| ABI | 8; provider ABI 1; no public change in E4/E5a |
| Session | one worker thread per session (production), inline mode for tests; 6-frame ring with a 64 MB cap and seek/decode/upload metrics |
| Providers | `media_null` (always), `media_mf` (Windows, H.264/HEVC best effort), `media_test` (tests only) |
| Frames | NV12/P010 two-plane upload through a 4-slot ring + YUV shader; BGRA8/RGBA8 fallback; D3D11VA surfaces imported through `ID3D11VideoProcessor`; `wn_video_batch` on D3D11 |
| Audio | E5b: WASAPI shared sink, linear resampler, audible master clock, device loss/recovery, silent fallback; audio-only still needs an MF audio-only open |
| Subtitles | E7a: SRT/WebVTT parser + cue index; E7b: host-added sidecars, selection/delay and an engine text overlay; no ASS/PGS |
| Video controls | E8a: engine-painted bar (play/pause, time/duration, seek, mute, volume), pointer drag and Space, disabled/error states; no host overlay |
| App player | none; `PlaybackCoordinator` + external fallback only |

What is missing is styled/bitmap subtitles (ASS/PGS) and the HDR path; the
element, the session contract, audio, the text subtitle overlay and the native
playback controls are in place.

## 1.1 Backend decision (2026-11-27)

The supported target is **Windows + Direct3D 11** for now:

- Renderer: **D3D11/DXGI only**. wgpu is parked; no Vulkan/macOS/Linux claim
  and no cross-backend parity gate in the MVP.
- Decoder: **Media Foundation** first, using D3D11VA where available.
- Audio: **WASAPI** shared mode.
- FFmpeg remains an optional software provider, not a hard dependency; it does
  not change the renderer choice.
- E8 is reduced to optional HDR/tonemap on D3D11. The wgpu lane returns only if
  cross-platform becomes a product requirement.

Consequences: one renderer path to test, no wgpu goldens, and a smaller surface
for driver bugs. The trade-off is Windows-only playback.

## 2. Wave sequence

Estimates are **agent wall-clock** with two implementation agents in parallel
plus one reviewer, including tests and evidence. They are not human-days and
they are not promises.

| Wave | Scope | Depends on | Wall-clock | Done when |
|---|---|---|---:|---|
| **E5a** | Worker thread, queues, Media Foundation video provider, RGB32 frames | E4 | 1.5–3 d | **DONE** — H.264 MP4 plays, seeks and loops in the offscreen harness; MKV is best-effort |
| **E5a1** | Texture ring, BGRA path, pooled decode, 6-frame queue, seek/queue/decode metrics, real 1080p/720p bench | E5a | 0.5–1 d | **DONE** — 1080p goes from 20.8 to ~28 fps and 720p reaches 30 fps; upload/UI/seek numbers published, remaining limits in §3.1 |
| **E5a.2** | One-shot `wn_media_snapshot_file` (BGRA8, lease, box scale) + real-file pixel/latency suite | E5a1 | 1–2 d | **DONE** — 320×180 thumbnails at 2 s/5 s, typed failures, no leaks, measured latency in `docs/media-thumbnails.md`; app cache still pending |
| **A11** | `<video>` in the host document, controls, coordinator binding, states | E4; can run with E5a | 1-2 d | Host shows a real player; without a provider it reports unavailable |
| **E5b** | WASAPI shared audio, resampler, audio master clock, device change | E5a | 1.5–3 d | **DONE** — real 60 s playback drifts 3.6 ms (max per-frame offset 16.3 ms), 0 underruns/resyncs; 51 deterministic + 11 device + 7 A/V checks |
| **E5c** | NV12/P010 planes, YUV shaders, D3D11VA import, rotation | E5a | 1.5–3 d | **DONE** — 1080p 29.9 fps, GPU import ~0.4 ms, software NV12 upload ~1.4 ms typical, color bars BT.601/709/2020 and rotation verified |
| **E6** | Optional FFmpeg LGPL provider, allowlist load, packaging | E5a/E5c | 3–6 d | MKV/HEVC/AV1 fixture matrix passes with the plugin, and the app still starts without it |
| **E7a** | SRT/VTT parser, cue index, signed delay, seek lookup | E5b | 0.5 d | **DONE** — deterministic parse of SRT/VTT, offsets and seek lookups gated by the `media` suite; no overlay |
| **E7b** | Host-added SRT/VTT tracks, selection/delay, engine text overlay | E7a | 1–2 d | **DONE** — active cue follows the master clock (audio or virtual), wraps in a UA box, never takes the pointer; ASS/PGS remain in phase D |
| **E8a** | Native `<video controls>`: layout, hit regions, overlay paint, seek/volume drag, Space | E4/E5a | 1–2 d | **DONE** — engine bar at 1280×720 and 160×90, real seek/volume, disabled/error states, no DOM fall-through |
| **E8b** | optional HDR/tonemap on D3D11 (wgpu parked) | E5c | 1–2 d | HDR reference frame, or explicitly deferred |

**MVP:** E5a + A11 + E5b → **4–6 calendar days** for a real player with audio.
**Full (D3D11, no wgpu):** E5a–E8b → **3–4 weeks**; add E6 if FFmpeg is wanted.

Parallelism is limited by shared hotspots: one agent owns `media_core.c` and
the renderer at a time; the app can work in parallel because it is another
repository.

## 3. E5a — first real video

### Status: DONE (2026-11-27)

Implemented in this wave:

- Per-session worker thread (`WN_MEDIA_THREADS=1`, product default) with the
  §3.6 ownership: provider calls only on the media thread, serial flush on seek,
  decoded ring of 6, media→UI event ring of 16 in the core (64 in the worker),
  500 ms decode lead, and a 500 ms close budget with detached workers counted
  in `media_thread_leaks`.
- `WN_MEDIA_THREADS=0` inline mode remains the deterministic suite default;
  `media_thread_test` opts into the worker at runtime.
- `media_mf` Windows provider: SourceReader on `FIRST_VIDEO_STREAM`, RGB32
  (ARGB32 fallback), `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING`, DXVA disabled
  for E5a, BGRA→RGBA with signed stride and padding crop. Probe/open/streams/
  duration/intrinsic size/read/decode/receive/seek/flush/EOF/close. E5a
  dejaba el audio deseleccionado; E5b/E5c añaden el audio y NV12/P010 con
  D3D11VA (el estado vigente está en `media-v1.md`).
- Built-in registration after `media_null` (`WN_MEDIA_MF=1`, default ON on
  Windows). No FFmpeg, no public ABI/blob change.

### Evidence (local fixtures, 6 s, 640×360, H.264/AAC)

- MP4: 36 frames presented on the D3D11 offscreen sink, PTS advanced from
  ~0.13 s, seek to 3 s landed at 3.03 s, PNGs `mf_first/mid/seek.png`, worst UI
  render frame ≈4.1 ms (budget 16 ms).
- MKV: MF opens it on this Windows and delivers a frame; when the OS splitter or
  codec is absent it returns a typed `UNSUPPORTED_*` error and `media_null`
  terminates the chain. Never a crash.
- `media_test` still produces the deterministic poster/first/seek/paused PNGs.

### Format limits

- Supported: MP4/MOV/M4V + H.264 (SDR 8-bit). HEVC needs the Microsoft HEVC
  extension; MKV/WebM and AV1/VP9 depend on the Windows build and are not
  advertised. Audio is ignored.
- Content rotation, NV12/P010, 10-bit and HDR are E5c/E8; a rotated file plays
  with coded dimensions in E5a.

### Out of scope (unchanged)

- HEVC without the Windows codec pack, MKV if the OS splitter is absent.
- Hardware zero-copy, NV12, HDR.
- Audio-only files (E5b leaves them blocked in the MF provider).

### Remaining after E5a

- E5b: **DONE** — WASAPI shared, resampler, audio master clock, device change; see §5.
- E5c: **DONE** — NV12/P010, YUV shaders, rotation, D3D11VA import; see §3.2.
- A11: real player UI in the host (separate repository).

## 3.1 E5a1 — measured playback performance

### Status: DONE (2026-11-27)

What changed:

- **Texture ring:** the D3D11 sink keeps 4 `DEFAULT` textures + SRVs per
  (size, format) and streams with `UpdateSubresource`; `release_texture`
  returns the slot to the free list. 92 uploads in the test create exactly 4
  textures. The id stays unique per upload so the core can hold/release safely.
- **BGRA path:** `WN_PIXEL_BGRA8` (additive enum, ABI stays 8/provider 1) and
  `DXGI_FORMAT_B8G8R8X8_UNORM`; MF hands its RGB32/ARGB32 buffer over without a
  channel swap or per-frame `malloc`. RGBA8 remains for `media_test`.
- **Pooled decode:** per-session ref-counted pool (max 12 buffers); 134 reuses
  over 6 allocations in the bench. A lease released after close cannot touch
  freed memory.
- **Queue/lead:** 6 frames, 500 ms decode lead, 64 MB byte cap that lowers the
  effective capacity for huge frames; drop-oldest and serial semantics
  unchanged. A decoder slower than realtime now reports `BUFFERING` instead of
  presenting irregular frames.
- **Seek:** `SEEKING` ends only when the first post-seek frame is actually
  presented; `seek_ms`, `decode_ms`, `upload_ms`, `queue_depth` and `dropped`
  are exposed through internal `wn_core_media_metrics` and `WN_MEDIA_LOG=1`.
- **MF:** hardware (DXVA) first with one automatic software fallback per
  session; `WN_MEDIA_MF_SOFTWARE=1` forces software for A/B.
- **Forward seek:** targets ahead of the last read sample (≤30 s) decode only
  the gap instead of rewinding to a keyframe; `flush()` no longer calls
  `IMFSourceReader::Flush` because that moves the next read to the end of MF's
  prefetch window. Backward seeks still use `SetCurrentPosition`.

### Measured (Intel HD Graphics, D3D11 offscreen, 3 s windows)

| | 1080p before | 1080p after | 720p before | 720p after |
|---|---:|---:|---:|---:|
| presented FPS | 20.8 | 26.2–28.9 | 28.8 | 29.9–30.2 |
| worst upload ms | 19.5 | 7.8–11.9 (typical 5–6) | 20.9 | 3.6–4.8 (typical 2.0) |
| worst UI frame ms | 105.0 | 8.0–12.0 | 44.9 | 3.8–7.7 |
| seek 0→5 s ms | 5903 | 5159–6123 | 2649 | 2274–2365 |
| seek 5→2 s ms | 2379 | 2129–2512 | 1052 | 916–952 |
| forward 2→2.5 s ms | n/a | 456–540 | n/a | 213–234 |
| forward 2.5→5 s ms | n/a | 2651–2887 | n/a | 1166–1245 |

### Remaining limits (honest)

- 1080p30 is decode-bound on this iGPU: `ReadSample` (decode + RGB32
  conversion) takes ~33–37 ms. FPS lands at 26-29; DXVA vs software is only a
  small delta because the CPU download dominates. E5c's NV12/D3D11VA path is
  the fix, not more queue tuning.
- A **long** seek `< 1.5 s` is impossible with the generated fixtures: they
  only have keyframes at 0 and ~8.33 s, so a 5 s seek must decode ~5.7 s. The
  measured number is GOP + decoder throughput. A 2 s GOP would land in the
  target; the code does not fake a pre-target frame.
- **Forward seek** no longer rewinds to a keyframe when the target is ahead of
  the last read sample (≤30 s): it decodes only the gap and the core drops
  frames below the target. Measured 2→2.5 s in 456–540 ms (1080p) / 213–234 ms (720p)
  and 2.5→5 s in 2651–2887 ms / 1166–1245 ms. Backward or crossing seeks still use
  `SetCurrentPosition`. `flush()` deliberately no longer calls
  `IMFSourceReader::Flush` because that flush leaves the next read at the end
  of MF's prefetched window (~6.1 s measured after seeking to 0).
- `upload < 2 ms` is not reachable for 1080p BGRA on this iGPU (~5–6 ms
  typical); the raw copy is ~1.2 ms and the driver texture copy is the rest.
  720p meets ~2 ms. E5c removes the copy.
- During a seek the decoder saturates the CPU and a UI frame can spike to
  ~40–50 ms; steady-state playback stays at ~8 ms (1080p) / ~4 ms (720p). The
  bench reports both numbers separately.

## 3.2 E5c — measured color and hardware

### Status: DONE (2026-11-29)

What changed:

- **Formats and sink.** `media_mf` negotiates **NV12** from SourceReader
  (advanced video processing first, legacy video processing as fallback) and
  **P010** when the native profile is 10-bit and the sink accepts it; RGB32/
  ARGB32 (BGRA8) remains the fallback. The D3D11 sink uploads NV12 as R8 + R8G8
  and P010 as R16 + R16G16 into a 4-slot ring (8 textures), creates both SRVs
  and renders with a YUV pixel shader. The BGRA/RGBA path is unchanged for
  `media_test` and fallback.
- **Shaders.** BT.601/BT.709/BT.2020 matrices and limited/full range come from
  `wn_video_frame.color`; the shader receives the precomputed rows, exact
  offsets (16/255, 128/255 for 8-bit; 64/1023, 512/1023 for 10-bit) and the
  P010 sample scale. Rotation 90/180/270 and the visible/texture crop are
  applied to the display UVs, so `object-fit` and clipping stay core geometry.
- **D3D11VA import.** The renderer creates its device with
  `D3D11_CREATE_DEVICE_VIDEO_SUPPORT` and exposes it through `device()`; the
  provider creates `IMFDXGIDeviceManager` and sets
  `MF_SOURCE_READER_D3D_MANAGER`. The sink imports the decoder's NV12/P010
  slice with `ID3D11VideoProcessorBlt` into a BGRA ring slot: no CPU readback,
  no per-frame texture allocation. D3D11 has no planar SRV, so this is a GPU
  conversion rather than literal zero-copy; the docs say so.
- **Fallback.** If the D3D manager, the device or the first sample is not
  hardware, the provider reports `hw=0`/`fallbacks++` and continues with
  software NV12. `WN_MEDIA_MF_SOFTWARE=1` forces the A/B path.
- **Metadata.** `MF_MT_YUV_MATRIX`, `MF_MT_VIDEO_NOMINAL_RANGE`,
  `MF_MT_VIDEO_PRIMARIES`, `MF_MT_TRANSFER_FUNCTION` and
  `MF_MT_VIDEO_ROTATION` are read from the native type; absent values default
  to BT.709 limited (HD) / BT.601 limited (SD).
- **Metrics.** `sink_stats.imports`, `metrics.native_imports`,
  `import_ms_last/worst`, `format` and process CPU are reported by
  `media_bench`; PNGs go to the run's `media/bench-<label>/` scratch
  directory (printed by `wn-cli test`).

### Measured (Intel HD Graphics, D3D11 offscreen, 3 s windows)

| | 1080p HW | 720p HW | 1080p NV12 SW | 720p NV12 SW |
|---|---:|---:|---:|---:|
| presented FPS | **29.9** | **29.9** | **29.9** | **29.9** |
| import typical/worst ms | 0.4–0.7 / 0.9 | 0.4 / 0.8 | — | — |
| upload typical/worst ms | — | — | **1.4 / 2.8** | **0.8 / 4.8** |
| process CPU | **1.6–2.6 %** | 2.1–3.1 % | 61–76 % | 23 % |
| worst UI frame ms | **1.5** | 1.1 | 3.1 | 5.0 |
| seek 0→5 s ms | 184 | 92 | 761 | 341 |
| seek 5→2 s ms | 28 | 24 | 406 | 162 |
| forward 2→2.5 s ms | 8 | 5 | 47 | 24 |
| forward 2.5→5 s ms | 30 | 30 | 434 | 154 |
| ring | 4 BGRA (VP) | 4 | 8 (4 Y + 4 UV) | 8 |

Evidence: `media_bench` on `bench-1080p.mp4`/`bench-720p.mp4`,
`bench-hw-*`/`bench-soft-*` PNGs, and `media_color_test` +
`verify_media_color.py` (100/100 probes: NV12 BT.709 limited/full, BT.601
limited, BT.2020 limited; P010 BT.709 limited/full and BT.601 limited;
rotations 90/180/270).

### Remaining limits (honest)

- **Not literal zero-copy.** D3D11 exposes no planar shader resource view for
  NV12/P010; the video processor converts the decoder surface into a renderer
  BGRA texture on the GPU. CPU readback and RGB32 conversion are gone; a GPU
  write remains.
- **HEVC Main10 is unavailable on the reference machine**
  (`MF_E_TOPO_CODEC_NOT_FOUND`). The 10-bit path is verified synthetically with
  P010; a real 10-bit fixture is skipped, not faked.
- **MF rotation metadata is source-dependent.** A generated MP4 with
  `rotate=90` reports `MF_MT_VIDEO_ROTATION=0` through this Windows source;
  the provider reads the attribute when present and the renderer is verified
  with synthetic 90/180/270 frames.
- **720p software upload has a driver spike** (worst 4.8 ms); the typical
  frame is 0.8 ms. The gate uses the typical frame and reports the worst.
- **Single ring per renderer.** Two simultaneous videos of different sizes or
  formats still recreate the ring; that is unchanged from E5a1.
- Rotation is display-space UV math; 90/270 swaps intrinsic/display dimensions
  and is covered by the synthetic test, but no real rotated fixture is
  available on this machine.

## 4. A11 — player in the app

### Scope
- Add a real `<video>` node (no `src`) to `app/index.html`, with a poster and a
  host-set source.
- Player overlay: title/episode context, timeline, play/pause, ±10 s, volume,
  mute, audio/subtitle menus, buffering/error/ended states, close/back.
- `PlaybackCoordinator` calls `wn_node_media_*`; events update the UI.
- `IPlaybackService` implementation over the engine; `ExternalPlayback` remains
  the fallback when no provider is registered.
- `PositionTracked=false` is shown as "posición no disponible", never as 0 %.
- Keyboard: space play/pause, arrows seek, Esc close.

### Out of scope
- PiP, playback rate, styled subtitles, chapter thumbnails.
- A second video surface or image-node fake.

### Gates
- The app opens an item, plays real video, seeks, pauses, resumes and closes.
- Without a provider: poster + explicit unavailable message + "Abrir con el
  sistema"; no fake controls.
- Screenshots at 1280×900 of poster, playing, paused, buffering, error.
- 242+ .NET tests and desktop/CLI selftests pass.

## 5. E5b — audio and A/V sync

### Status: DONE (2026-11-30)

Implemented in this wave:

- `media/audio/audio_wasapi.c`: WASAPI **shared**, event-driven, engine period
  (~10 ms), 200 ms ring and a render thread. `GetMixFormat` negotiation to
  F32/PCM16, gain applied on the next buffer, `IMMNotificationClient` plus
  `AUDCLNT_E_DEVICE_INVALIDATED` for device loss. COM stays on the media and
  render threads; the UI only reads atomics (including a cached audible clock).
- `media/audio/audio_convert.c`: deterministic linear resampler with exact
  integer positions and explicit mono/stereo/5.1 remapping. No external
  dependency.
- `media/audio/audio_session.c`: lazy open on the first audio frame, typed
  `wn_audio_state`, LOST/RESTORED edges, 3-attempt reopen while the session is
  alive, silent fallback, and the clock/gain/volume/mute seams.
- `media/mf/audio.c`: the same `SourceReader` exposes the first audio stream
  (`ANY_STREAM`); float32 output with a PCM16 fallback, pooled audio frames,
  audio EOS that does not end the video.
- `clock.c`: the audible position is the master while playing; the virtual
  clock is unchanged when there is no sink, no stream, the node is silent
  (`AUDIO_OFF`), the device is lost or the session is paused.
- Drift policy: 40 ms late-window for video against the audio clock, hold the
  last frame on an empty queue, 500 ms sustained-separation resync counter.
- Open flags: `WN_MEDIA_OPEN_AUDIO_AUTO/MUTED/OFF` (additive, no ABI bump).
  `muted` keeps the device open at gain 0 so volume/mute apply in the next
  buffer and unmute never re-anchors.

### Measured (Intel HD Graphics + "High Definition Audio Device", shared 48 kHz stereo)

| Test | Result |
|---|---|
| `media_audio_test` (51 checks, no device) | 440 Hz tone 44.1k S16 mono → 48k F32 stereo: 48 000 frames, RMS 0.354, 440 Hz; 60 s simulated at 60 fps: max per-frame offset **16.666 ms**, no resync |
| `media_audio_device_test` (11 checks) | mix 48 000 Hz/2/F32, latency **22 000 µs**, 20×20 ms written, audible clock advanced 800 ms |
| `media_audio_av_test` (7 checks, real 60 s) | `av-60s.mp4` H.264 640×360/30 + AAC 48k stereo, worker path: 1 770 frames in 62 s, per-frame offset max **16.292 ms** (p99 15.604), **accumulated drift 3.646 ms**, underruns 0, resyncs 0 |

The accumulated drift is `(last video pts − first pts) − (last audio clock −
first clock)`, i.e. the separation of the two timelines, not the one-frame
quantisation. `media_mf_smoke` now also decodes the AAC track of
`test-h264-aac.mp4` and writes it to the device (25 checks).

### Remaining limits (honest)

- **Audio-only** files still fail in the MF provider: `probe/open` require a
  video stream. The sink, the clock and the session seams are ready; an
  audio-only open needs `mf_read_info`/`read` to accept a missing video
  stream and the session to reach ENDED on audio EOF.
- Device loss is exercised by the fake sink and the notification client is
  wired, but a real unplug/replug was not reproduced on this machine; the
  reopen path is covered deterministically.
- The mix format is limited to F32/PCM16, 1..8 channels, 8 kHz..192 kHz. Other
  shared-mode formats report a typed failure and fall back to silent video.
- No audio effects, equalizer, playback rate or track selection (E6/E7+).

## 6. E5c — color and hardware

### Status: DONE (2026-11-29) — see §3.2 for the measured evidence

- Plane upload for NV12 and P010, YUV shaders with BT.601/709/2020 matrices.
- `object-fit`, rotation metadata, 10-bit, color range.
- D3D11VA `device()` + `import_native` through `ID3D11VideoProcessor`;
  automatic software NV12 fallback with an `imports` counter.
- wgpu is out of scope for the current target; no fake hardware path.

## 7. E6 — optional FFmpeg provider

- Separate DLL/static target, LGPL notices, no linking into the core.
- Loaded by `wn_app_load_media_provider` from an allowlist; never from a media
  path, a document or a network URL.
- MKV/HEVC/AV1/VP9 and audio formats; software decode first.
- The shipped build starts and plays Media Foundation formats without it.
- Fixture matrix with known hashes/frames; skipped cells are explicit.

## 8. E7 — subtitles

### E7a — parser and cue lookup: DONE (2026-11-29)

- `src/runtime/media/subtitles/` (`parse.c`, `index.c`, `io.c`, `pool.c`,
  `api.c` and `subtitles_internal.h`): SRT and
  WebVTT parser, cue index and lookup. No public ABI, no provider, no blob
  change.
- SRT `HH:MM:SS,mmm --> HH:MM:SS,mmm`; WebVTT `MM:SS.mmm` /
  `HH:MM:SS.mmm` with optional settings after the arrow. BOM, CRLF/LF,
  optional cue ids, multi-line text, overlapping cues and out-of-order
  files are accepted.
- Cues are microseconds, immutable and stable-sorted by start. Text is
  plain UTF-8 with `\n`; only `<i>/<b>/<u>` are stripped. Malformed blocks
  are skipped and counted with a line-numbered diagnostic.
- `subtitle_delay_ms` is applied at lookup (`position - offset`), never by
  mutating cues. Active lookup is binary search plus a prefix max-end scan;
  `wn_subtitles_next()` schedules the next cue. Seek uses the same path.
- Limits: 16 MB per file, whole-file UTF-8 validation, no ASS/PGS, no
  styling, no bidi. WebVTT NOTE/STYLE/REGION blocks count as malformed
  cues. Embedded MKV text tracks and language selection are not wired yet.
- Evidence: `media/subtitles_test.c` (160 checks in E7a, 211 after the
  E7b track set: SRT/VTT, BOM/CRLF, ids, tags, overlaps and stable ties,
  malformed/negative/inverted skips, exact boundaries, positive/negative
  offsets, seek jumps, file/missing/corrupt/oversized errors and a
  repeated-load leak gate on the module's live counters). The `media` suite
  compiles it with `/W4 /WX`.

### E7b — host-selected tracks and the overlay: DONE (2026-11-30)

**Decision: tracks are added by the host at runtime, not parsed from
`<track>`.** The app already indexes sidecar files in its own database, so the
engine exposes them as a per-node runtime API. A document-level `<track>`
would add a section to the blob and force a format change that is already
queued for other features, without giving the app anything it cannot do
today. The blob is unchanged in this wave.

API (additive in ABI v8; `include/webnative.h`):

```c
wn_status wn_node_media_add_subtitle(wn_app *, wn_node_id, const char *path,
                                     const char *lang, const char *label,
                                     int is_default);
wn_status wn_node_media_clear_subtitles(wn_app *, wn_node_id);
int       wn_node_media_subtitle_count(wn_app *, wn_node_id);
wn_status wn_node_media_select_subtitle(wn_app *, wn_node_id, int index);
int       wn_node_media_subtitle_selected(wn_app *, wn_node_id);
```

- `select_subtitle` (`-1` = off) and `set_subtitle_delay` stop returning
  `WN_ERR_UNSUPPORTED` and drive the parser. Adds are loaded once
  (`wn_subtitles_load_file_ex`: IO / parse / memory are typed) and held in a
  `wn_subtitle_set` (`media/subtitles/tracks.c`, max 16 per node).
- The view owns one set per `<video>` node, keyed by the opaque node handle.
  A document replacement clears them like a closed session; the app re-adds
  its sidecars for the new nodes.
- **Timing:** before each display-list build the UI thread calls
  `wn_core_media_position_us()` — the audible position while the audio sink is
  master, the virtual anchor otherwise — and asks the selected set for the
  active cues. So the cue boundary uses exactly the clock the presenter used
  on that tick. `delay_ms` is applied at lookup (`position - delay`), never by
  rewriting cues.
- **Event:** ABI v8 has no cuechange slot in `wn_media_event_type` and this
  wave may not add a public event struct, so a cue change is reported through
  the internal `wn_view_on_subtitle_change()` hook (`wn_view.h`, not
  installed). It fires once per resolve when the active set changes, with the
  composed text and the cue window. A future public event can map it 1:1.
- **Overlay:** `core/paint/overlay.c:build_subtitles()` paints one box near
  the bottom of the video content box, centered, with a `0xCC000000`
  background and the page's own font family/size/weight and line-height
  through the engine atlas. The box goes to the overlay solid batch (after
  the frame and the native controls) and the glyphs to the shared glyph
  stream, so a layered replay still draws them in the right order. Cue text
  wraps to the box width; a single unbreakable overlong line uses the existing
  ellipsis.
- **Not a node:** the overlay has no hit box. `wn_core_node_at()` over the cue
  still returns the `<video>` and the pointer/router is untouched.
- Limits: no `::cue` styling, no `line`/`align`/`size`/region from WebVTT, no
  ASS/SSA (libass, `WN_MEDIA_LIBASS=ON`) and no PGS/VobSub bitmap overlay.
  Those stay in phase D.
- Evidence: `subtitles_test` (211 checks: track set, default selection,
  off, delay both signs, overlap window/signature, track cap, typed load
  status) plus `media_abi_test` (API, selection, delay, clear, document
  replacement, symbols) and `media_frame_test` + `verify_media_frames.py`
  (composed text, glyph/overlay growth, off restores the exact video-only
  list, pointer stays on the video, PNG probes for text presence, centering,
  bottom placement, box darkening, wrapping and two overlapping cues).

What a future document-level `<track>` would need on top of this: a blob
section/flag on the `<video>` record (blob v10), a frontend emission for
`<track src kind srclang label default>`, loader validation of those paths,
and mapping document order to the same `add_subtitle` call so the parser,
selection, timing and overlay stay the only implementation.

## 9. E8a — native controls (DONE 2026-11-29)

### Scope

`WN_MEDIA_FLAG_CONTROLS` now means the engine paints and routes the bar. There is
no host overlay, no fake progress and no public ABI/blob change.

Implemented in `src/runtime/media/controls/` (with `media_controls.h`):

- Layout from the node content box: bar height `clamp(16% of box height, 20, 40)`,
  hidden below 72×18. Regions: play/pause, time, flexible seek, volume and mute;
  time and volume drop out before the seek does.
- Paint after the frame through a dedicated overlay solid batch list (text
  through the engine atlas), clipped to the item and honoring item/group opacity.
  Always visible; no auto-hide, timers or extra ticks.
- State from the live session: playing/paused icon, real position/duration,
  seek fill, volume fill, muted icon; IDLE/OPENING disabled, ERROR error palette.
  `--:--` and a disabled seek when the duration is unknown.
- Hit test before the DOM/video node: a control press returns the video node but
  never enters press/select and never bubbles to an actionable ancestor.
  Seek/volume drags clamp to the bar; `pointer_leave` cancels the drag.
- Internal media focus on a press inside the node; Space toggles play/pause when
  ready, and a focused text input always wins. No Tab focus, arrows or
  host-specific shortcuts.

Out of scope: fullscreen, PiP, playback rate, subtitle/audio track menus,
auto-hide and an icon system beyond the built-in geometry.

### Evidence

`src/runtime/tests/media/media_controls_test.c` + `verify_media_controls.py`
inside the `media` suite:

- 93 checks: layout at 960×540 and 160×90, time formatting, region classification, no overlap,
  no fall-through, play/pause/seek/mute/volume against the session, seek and
  volume drag clamping, Space with/without focus, IDLE/ERROR behaviour and no
  frame leaks.
- PNGs: `controls_playing.png`, `controls_paused.png` (1280×720, real frame +
  bar), `controls_disabled.png`, `controls_error.png` and the 160×90
  `controls_narrow.png` crop.
- The fixture blob is pinned (`media_controls`) and the bar is D3D11 only for
  this wave; wgpu replays the overlay pass over the poster/placeholder but still
  has no video sink.

### Limits

- 1080p/720p decode and upload limits from E5a1 are unchanged.
- The audio sink exists (E5b): mute/volume reach the device on the next buffer.
- The bar is not a DOM node: no accessibility tree entry beyond the `video`
  element and no text selection.

## 9.1 E8b — HDR on D3D11 (wgpu parked)

- wgpu is not part of the current target; the stub remains and no parity claim
  is made.
- Optional HDR swapchain/tonemap and 10-bit reference frames on D3D11.
- If cross-platform becomes a requirement, reopen the wgpu lane with its own
  gates; the session/provider ABI does not need to change.

## 10. Risks and decisions

| Risk | Mitigation |
|---|---|
| HEVC needs the Microsoft codec pack | Detect and report; FFmpeg optional covers it |
| MKV support varies by Windows build | Probe with MF; fall back to FFmpeg |
| FFmpeg licensing and DLL size | Separate optional provider, notices, allowlist |
| A/V drift | Audio master clock, measured gate |
| GPU/driver variance | D3D11 only for now; fixed backend for goldens, tolerance, layout/text asserts |
| Windows-only renderer | Explicit product decision; wgpu can return later behind the same sink contract |
| Agent overconfidence | Evidence per wave: PNG, log, tests, review |
| App/engine contract drift | ABI 8 frozen during E5; additive only with review |

Open decisions for the owner:
1. Ship Media Foundation only, or FFmpeg as the default optional provider?
2. Subtitles in the engine overlay or app overlay for SRT first?
3. Minimum Windows version and HEVC policy.
4. Whether wgpu is a supported playback backend or a fallback renderer.

## 11. Definition of done for the media milestone

- A local H.264 MP4/MKV plays in the host with audio, seek, pause, volume and
  a clear error state.
- Without a provider, the app remains honest: poster, unavailable message and
  external open.
- `media_test`, session, frame, blob and ABI suites pass without a decoder.
- A real-codec fixture matrix passes on the target machine.
- No blob compatibility shim, no image-node video, no fake player, no codec
  linked into the core.
