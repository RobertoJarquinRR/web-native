# Media work paused — 2026-11-29

## Why
The weekly OpenCode Go usage limit stopped the E5c and A13 subagents. They
errored before producing commits or file changes; there is no half-written
code to recover.

## Safe state (merged)
- Engine main: `b775d3e` — E5a.2 snapshot API merged.
- Gallery main: `f6b97b7` — SDK headers for snapshots; A11 player and E5a.1
  playback are merged.
- E5a.1 performance: texture ring, BGRA path, pooled decode, 6-frame queue,
  metrics; 720p ~30 fps, 1080p 26–29 fps on the Intel HD.
- A11 player: real MP4 playback, pause/seek/volume, honest unavailable state.
- A10: grouped counts, SLAYERS reparse, card/title/meta polish.

## Empty worktrees (no changes)
- `C:\Proyects\webnative-wt\e5c-yuv` — branch `wave/e5c-yuv`, at main.
- `C:\Proyects\gallery-wt\wave-a13` — branch `wave/a13-thumbs`, at main.
They can be kept, reset, or removed; recreating them later loses nothing.

## Next waves
### E5c — NV12/P010 + YUV + D3D11VA
Goal: remove the MF RGB32 CPU download and reach 1080p30. Prefer NV12/P010
from SourceReader, upload 2 planes, YUV shaders (BT.601/709, limited/full),
D3D11VA import with software fallback. Keep the texture ring and BGRA fallback.
Gate: 1080p 30 fps sustained, CPU upload <2 ms, color bars within tolerance,
seek/frames still correct.

### A13 — thumbnails in the gallery
Use `wn_media_snapshot_file` (E5a.2), cache PNGs under
`%LOCALAPPDATA%\WebNativeGallery\cache\thumbs`, background workers, 320×180,
10% position clamped 1–120 s, sidecar priority, series first episode,
placeholder on failure. No UI blocking and no fake images.
Contract: `docs/media-thumbnails.md`.

### E5b — WASAPI audio
After E5c, add WASAPI shared audio, resampler, master clock, device change and
A/V drift measurement.

### A12 — player chrome (deferred)
Remove the persistent “Reanudar” overlay, add a timeline thumb, compact the
bottom deck. App-only.

## Resume
1. `git status` in both worktrees should stay clean; if not, commit or discard
   before starting.
2. Recreate/rebase the branches from the current mains.
3. Run the waves with the scopes above; do not mix E5c and A13 files.
4. Rebuild engine Release and publish `sdk` before testing the app.
