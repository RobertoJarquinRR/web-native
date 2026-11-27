# Media roadmap after E4

> **Status:** E3a (video element, blob v7, media ABI), E4 (inline session,
> `media_test`, RGBA sink) and **E5a (per-session worker + Media Foundation
> H.264, RGB32→RGBA8)** are implemented. This document is the execution plan for
> the remaining media work. `docs/media-v1.md` remains the contract; this file
> only sequences it.
>
> **Rule:** a wave is done only with build, tests, real evidence (frame PNG or
> app screenshot), and review. "Compiles" is not done. No fake playback.

## 1. Baseline today

| Area | State |
|---|---|
| `<video>` element | kind 6, optional media section, source-less host-bound nodes |
| Blob | v7, single reader, no v6 compatibility |
| ABI | 8; provider ABI 1; no public change in E4/E5a |
| Session | one worker thread per session (production), inline mode for tests |
| Providers | `media_null` (always), `media_mf` (Windows, H.264/HEVC best effort), `media_test` (tests only) |
| Frames | RGB32→RGBA8 upload + `wn_video_batch` on D3D11; wgpu has no video sink |
| Audio | none (E5b) |
| Subtitles | none |
| App player | none; `PlaybackCoordinator` + external fallback only |

What is missing is exactly the real decode/audio/subtitle/UI stack, not the
element or the session contract.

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
| **A11** | `<video>` in the gallery document, controls, coordinator binding, states | E4; can run with E5a | 1–2 d | App shows a real player; without a provider it reports unavailable |
| **E5b** | WASAPI shared audio, resampler, audio master clock, device change | E5a | 1.5–3 d | Video + audio stay within 20 ms over 60 s |
| **E5c** | NV12/P010 planes, YUV shaders, D3D11VA import, rotation | E5a | 1.5–3 d | 1080p NV12 frame upload < 2 ms CPU; 10-bit path verified |
| **E6** | Optional FFmpeg LGPL provider, allowlist load, packaging | E5a/E5c | 3–6 d | MKV/HEVC/AV1 fixture matrix passes with the plugin, and the app still starts without it |
| **E7** | SRT/VTT parsing, timing, overlay, seek correctness | E5b | 0.5–1 d | Subtitles follow seek within one frame |
| **E7b** | ASS/SSA via libass, PGS bitmap overlay | E7 | 2–4 d | Styled and bitmap subtitles render correctly |
| **E8** | optional HDR/tonemap on D3D11 (wgpu parked) | E5c | 1–2 d | HDR reference frame, or explicitly deferred |

**MVP:** E5a + A11 + E5b → **4–6 calendar days** for a real player with audio.
**Full (D3D11, no wgpu):** E5a–E8 → **3–4 weeks**; add E6 if FFmpeg is wanted.

Parallelism is limited by shared hotspots: one agent owns `media_core.c` and
the renderer at a time; the app can work in parallel because it is another
repository.

## 3. E5a — first real video

### Status: DONE (2026-11-27)

Implemented in this wave:

- Per-session worker thread (`WN_MEDIA_THREADS=1`, product default) with the
  §3.6 ownership: provider calls only on the media thread, serial flush on seek,
  decoded ring of 3, media→UI event ring of 64, 250 ms decode lead, and a 500 ms
  close budget with detached workers counted in `media_thread_leaks`.
- `WN_MEDIA_THREADS=0` inline mode remains the deterministic suite default;
  `media_thread_test` opts into the worker at runtime.
- `media_mf` Windows provider: SourceReader on `FIRST_VIDEO_STREAM`, RGB32
  (ARGB32 fallback), `MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING`, DXVA disabled
  for E5a, BGRA→RGBA with signed stride and padding crop. Probe/open/streams/
  duration/intrinsic size/read/decode/receive/seek/flush/EOF/close. Audio
  deselected.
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
- Audio (E5b).

### Remaining after E5a

- E5b: WASAPI, resampler, audio master clock, device change.
- E5c: NV12/P010, YUV shaders, rotation, D3D11VA import.
- A11: real player UI in the gallery app (separate repository).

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

- WASAPI shared mode, ~10 ms buffer, linear resampler.
- Audio sink is the master clock when audio exists; wall clock otherwise.
- Underrun policy, device change, `muted`, volume, video-only/audio-only.
- Measure drift for 60 s and assert < 20 ms.
- Without WASAPI, video still plays silent and reports the audio state.

## 6. E5c — color and hardware

- Plane upload for NV12 and P010, YUV shaders with BT.601/709 matrices.
- `object-fit`, rotation metadata, 10-bit, color range.
- D3D11VA `device()` + `import_native`; automatic software fallback with an
  `imports` counter.
- wgpu is out of scope for the current target; no fake hardware path.

## 7. E6 — optional FFmpeg provider

- Separate DLL/static target, LGPL notices, no linking into the core.
- Loaded by `wn_app_load_media_provider` from an allowlist; never from a media
  path, a document or a network URL.
- MKV/HEVC/AV1/VP9 and audio formats; software decode first.
- The shipped build starts and plays Media Foundation formats without it.
- Fixture matrix with known hashes/frames; skipped cells are explicit.

## 8. E7 — subtitles

- SRT/VTT: parse, cue lookup, time offset, seek, language preference.
- Overlay in the engine (not a fake image) with the existing text renderer;
  plain style first.
- ASS/SSA via libass (optional target); PGS bitmap overlay.
- Subtitle menus in the app read the existing `subtitle_tracks` data.

## 9. E8 — HDR on D3D11 (wgpu parked)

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

- A local H.264 MP4/MKV plays in the gallery with audio, seek, pause, volume and
  a clear error state.
- Without a provider, the app remains honest: poster, unavailable message and
  external open.
- `media_test`, session, frame, blob and ABI suites pass without a decoder.
- A real-codec fixture matrix passes on the target machine.
- No blob compatibility shim, no image-node video, no fake player, no codec
  linked into the core.
