# Gradient fills (blob v10 behaviour wave)

The format wave emitted the data: every node carries a 24-byte `WnBlobFill`
and the optional `STOPS` section (see [`blob-v10.md`](blob-v10.md)). This
wave paints it. Nothing in the blob, the ABI or `include/` changes.

## Geometry

One gradient replaces the node's background fill with one SDF quad: the same
six vertices, the same rounded-corner coverage and the same 1 px antialias
band as a solid fill (`WN_SHAPE_GRADIENT_LINEAR` / `_RADIAL` in
`wn_vertex.mode`). A gradient node that also declared `background-color`
paints that colour first and the gradient over it, and an opaque border keeps
its ring with the gradient inset by the border width, exactly like the solid
path.

The CSS descriptor is resolved to box-local terms once, in
`core/paint/gradient.c`:

- **linear**: the CSS angle (0 = to top, 90 = to right) becomes the unit
  screen direction `(sin a, -cos a)`. The gradient line length is
  `L = |w sin a| + |h cos a|`, the projection of the box on that direction,
  so `t = 0.5 + dot(uv - 0.5, axis)` with
  `axis = (w sin a / L, -h cos a / L)`. A 45 degree gradient is 45 degrees on
  screen for any aspect ratio; it is not the box diagonal.
- **radial**: `t = length((uv - centre) / radii)`. An explicit radius
  fraction is a percentage of the gradient box: a circle resolves against
  `sqrt(w^2 + h^2) / sqrt(2)`, an ellipse against each axis. Radius 0 means
  *farthest corner*: the circle through the farthest pixel corner, or the
  box-shaped ellipse scaled until its corner reaches it.
- **repeating**: the flag wraps `t` in `[0, 1)`.

## Interpolation space

stops interpolate in **straight sRGB with premultiplied alpha**, which is the
CSS default for `linear-gradient()` / `radial-gradient()` (CSS Images 3;
`in oklab` and friends are not in the subset). Colours are stored straight and
premultiplied only for the lerp, so a transparent stop cannot darken the edge.
The evidence page pins it: a black -> `#808080` -> white gradient reads 65 at
the 25.5% position; a linear-light ramp would read about 93.

## Renderer

The D3D11 backend adds one pixel shader and one 288-byte constant buffer
(`WnD3D11.gradient_params`):

```
cbuffer GradientParams : register(b0) {
  float4 g_params;   /* kind, stop count, repeating */
  float4 g_axis;     /* linear: axis.xy; radial: centre.xy + radii.zw */
  float4 g_stop_pos[8];
  float4 g_stop_rgba[8];
};
```

Gradient vertices live in the existing solid stream, so paint order, clipping
and the layer replay need no new range type. The vertex stores its descriptor
index in the free `half_width` slot; `draw_solid_span` splits plain, shape
and gradient runs and draws each gradient quad as six vertices after one
constant-buffer update. A page without gradients issues exactly the old calls.

The wgpu backend is parked: `renderer_wgpu_shaders.h` carries the WGSL twin
of the shader (same uniform layout), but the pipeline and the per-quad uniform
are not wired yet. A wgpu build still compiles and treats gradient vertices as
shape quads.

## Loader note

The v10 loader used to require non-decreasing stop positions across the whole
`STOPS` section. The section is a concatenation of per-node ranges in node
order, so every gradient after the first restarts at its own 0.0 and a page
with two gradients was rejected. The check is now per range (`stop_offset ..
stop_offset + stop_count`), as the format documents; the per-record `0..1`
bounds are unchanged and the existing blob-suite rejections still hold.

## Evidence

`src/runtime/tests/css/verify_gradients.py` (run by the css suite) emits
`gradient.html` and renders it to `render_gradient.png`:

| box | CSS | probe | expected |
|---|---|---|---|
| `.linear` 100x60 at (20,20) | `to right, #000 -> #fff` | x=44/69/94 | 62 / 126 / 190 |
| `.diagonal` 100x60 at (20,100) | `45deg, #000 -> #fff` | (60,140) = (70,150) | 96 (t = 0.375) |
| `.radial` 100x100 at (20,180) | `circle at 50% 50%, #fff -> #000` | centre / 25 px right / corner | 252 / 163 / 3 |
| `.stops` 100x40 at (200,20) | three stops, radius 8 | (225,40) / corner | 65 / page background |

Expected values are computed from the CSS geometry with the pixel centre at
+0.5; the tolerance is 3 levels (8-bit rounding and the D3D11 pixel-centre
rule).
