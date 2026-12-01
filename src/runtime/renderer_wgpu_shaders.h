/*
 * renderer_wgpu_shaders.h - WGSL sources for the wgpu-native backend.
 *
 * Private to renderer_wgpu.c. The strings are plain static data (no wgpu type
 * is named here); they live in their own file so the renderer translation unit
 * stays under the size ratchet.
 */
#ifndef WN_RENDERER_WGPU_SHADERS_H
#define WN_RENDERER_WGPU_SHADERS_H

static const char *kShaderWGSL =
    "struct VSOut {\n"
    "  @builtin(position) position: vec4<f32>,\n"
    "  @location(0) color: vec4<f32>,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(@location(0) position: vec2<f32>, @location(1) color: vec4<f32>) -> VSOut {\n"
    "  var out: VSOut;\n"
    "  out.position = vec4<f32>(position, 0.0, 1.0);\n"
    "  out.color = color;\n"
    "  return out;\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VSOut) -> @location(0) vec4<f32> {\n"
    "  return in.color;\n"
    "}\n";

/* Rounded shapes: the quad covers the whole rect and the pixel shader keeps
 * the analytic rounded-box edge (see the D3D11 twin). Corner AA is 1 px wide
 * and driven by fwidth, but only inside the corner quadrant so straight edges
 * keep the exact pixel-centre rule of the old tessellated polygon. */
static const char *kShapeShaderWGSL =
    "struct VSOut {\n"
    "  @builtin(position) position: vec4<f32>,\n"
    "  @location(0) color: vec4<f32>,\n"
    "  @location(1) rect: vec4<f32>,\n"
    "  @location(2) params: vec4<f32>,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(@location(0) position: vec2<f32>, @location(1) color: vec4<f32>,\n"
    "           @location(2) rect: vec4<f32>, @location(3) params: vec4<f32>) -> VSOut {\n"
    "  var out: VSOut;\n"
    "  out.position = vec4<f32>(position, 0.0, 1.0);\n"
    "  out.color = color;\n"
    "  out.rect = rect;\n"
    "  out.params = params;\n"
    "  return out;\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VSOut) -> @location(0) vec4<f32> {\n"
    "  let half_size = (in.rect.zw - in.rect.xy) * 0.5;\n"
    "  let center = in.rect.xy + half_size;\n"
    "  let p = in.position.xy - center;\n"
    "  let half_width = in.params.y;\n"
    "  let ring = in.params.w > 1.5;\n"
    "  var b = half_size;\n"
    "  var r = in.params.x;\n"
    "  if (ring) { b = b - vec2<f32>(half_width); r = r - half_width; }\n"
    "  r = max(r, 0.0);\n"
    "  let q = abs(p) - b + vec2<f32>(r);\n"
    "  let sd = min(max(q.x, q.y), 0.0) + length(max(q, vec2<f32>(0.0))) - r;\n"
    "  let d = select(sd, abs(sd) - half_width, ring);\n"
    "  var coverage = select(0.0, 1.0, d <= 0.0);\n"
    "  if (in.params.z > 0.0 && q.x > 0.0 && q.y > 0.0) {\n"
    "    let w = max(fwidth(d), 1e-5) * in.params.z;\n"
    "    coverage = 1.0 - smoothstep(-0.5 * w, 0.5 * w, d);\n"
    "  }\n"
    "  return vec4<f32>(in.color.rgb, in.color.a * coverage);\n"
    "}\n";

/* Blob v10 gradient twin (parked: the wgpu backend still draws gradient
 * vertices with the shape pipeline). Same vertex and SDF edge as the shape
 * shader; the stops ride in a uniform block laid out exactly like the D3D11
 * constant buffer (params, axis, 8 float4 positions, 8 float4 colours).
 * Straight sRGB with premultiplied alpha, the CSS default. */
static const char *kGradientShaderWGSL =
    "struct GradientParams {
"
    "  params: vec4<f32>,
"
    "  axis: vec4<f32>,
"
    "  stop_pos: array<vec4<f32>, 8>,
"
    "  stop_rgba: array<vec4<f32>, 8>,
"
    "};
"
    "@group(0) @binding(0) var<uniform> g: GradientParams;
"
    "
"
    "struct VSOut {
"
    "  @builtin(position) position: vec4<f32>,
"
    "  @location(0) color: vec4<f32>,
"
    "  @location(1) rect: vec4<f32>,
"
    "  @location(2) params: vec4<f32>,
"
    "};
"
    "
"
    "@vertex
"
    "fn vs_main(@location(0) position: vec2<f32>, @location(1) color: vec4<f32>,
"
    "           @location(2) rect: vec4<f32>, @location(3) params: vec4<f32>) -> VSOut {
"
    "  var out: VSOut;
"
    "  out.position = vec4<f32>(position, 0.0, 1.0);
"
    "  out.color = color;
"
    "  out.rect = rect;
"
    "  out.params = params;
"
    "  return out;
"
    "}
"
    "
"
    "fn sample_stops(t: f32) -> vec4<f32> {
"
    "  let count = i32(g.params.y);
"
    "  if (t <= g.stop_pos[0].x) { return g.stop_rgba[0]; }
"
    "  if (t >= g.stop_pos[count - 1].x) { return g.stop_rgba[count - 1]; }
"
    "  var result = g.stop_rgba[0];
"
    "  for (var i = 1; i < 8; i = i + 1) {
"
    "    if (i >= count) { break; }
"
    "    let p0 = g.stop_pos[i - 1].x;
"
    "    let p1 = g.stop_pos[i].x;
"
    "    if (t >= p0 && t <= p1) {
"
    "      let f = clamp((t - p0) / max(p1 - p0, 1e-5), 0.0, 1.0);
"
    "      let a = g.stop_rgba[i - 1];
"
    "      let b = g.stop_rgba[i];
"
    "      let pa = vec4<f32>(a.rgb * a.a, a.a);
"
    "      let pb = vec4<f32>(b.rgb * b.a, b.a);
"
    "      let pc = mix(pa, pb, vec4<f32>(f));
"
    "      result = vec4<f32>(pc.rgb / max(pc.a, 1e-5), pc.a);
"
    "    }
"
    "  }
"
    "  return result;
"
    "}
"
    "
"
    "@fragment
"
    "fn fs_main(in: VSOut) -> @location(0) vec4<f32> {
"
    "  let half_size = (in.rect.zw - in.rect.xy) * 0.5;
"
    "  let center = in.rect.xy + half_size;
"
    "  let p = in.position.xy - center;
"
    "  let r = max(in.params.x, 0.0);
"
    "  let q = abs(p) - half_size + vec2<f32>(r);
"
    "  let sd = min(max(q.x, q.y), 0.0) + length(max(q, vec2<f32>(0.0))) - r;
"
    "  var coverage = select(0.0, 1.0, sd <= 0.0);
"
    "  if (in.params.z > 0.0 && q.x > 0.0 && q.y > 0.0) {
"
    "    let w = max(fwidth(sd), 1e-5) * in.params.z;
"
    "    coverage = 1.0 - smoothstep(-0.5 * w, 0.5 * w, sd);
"
    "  }
"
    "  let size = max(in.rect.zw - in.rect.xy, vec2<f32>(1e-5, 1e-5));
"
    "  let uv = (in.position.xy - in.rect.xy) / size;
"
    "  var t: f32;
"
    "  if (g.params.x > 1.5) {
"
    "    let d = (uv - g.axis.xy) / max(g.axis.zw, vec2<f32>(1e-5, 1e-5));
"
    "    t = length(d);
"
    "  } else {
"
    "    t = 0.5 + dot(uv - vec2<f32>(0.5), g.axis.xy);
"
    "  }
"
    "  if (g.params.z > 0.5) {
"
    "    t = t - floor(t);
"
    "  } else {
"
    "    t = clamp(t, 0.0, 1.0);
"
    "  }
"
    "  let c = sample_stops(t);
"
    "  return vec4<f32>(c.rgb, c.a * coverage * in.color.a);
"
    "}
";

static const char *kTextShaderWGSL =
    "@group(0) @binding(0) var atlas_texture: texture_2d<f32>;\n"
    "@group(0) @binding(1) var atlas_sampler: sampler;\n"
    "\n"
    "struct VSOut {\n"
    "  @builtin(position) position: vec4<f32>,\n"
    "  @location(0) uv: vec2<f32>,\n"
    "  @location(1) color: vec4<f32>,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(@location(0) position: vec2<f32>, @location(1) uv: vec2<f32>,\n"
    "           @location(2) color: vec4<f32>) -> VSOut {\n"
    "  var out: VSOut;\n"
    "  out.position = vec4<f32>(position, 0.0, 1.0);\n"
    "  out.uv = uv;\n"
    "  out.color = color;\n"
    "  return out;\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VSOut) -> @location(0) vec4<f32> {\n"
    "  let coverage = textureSample(atlas_texture, atlas_sampler, in.uv).r;\n"
    "  return vec4<f32>(in.color.rgb, in.color.a * coverage);\n"
    "}\n";

static const char *kImageShaderWGSL =
    "@group(0) @binding(0) var image_texture: texture_2d<f32>;\n"
    "@group(0) @binding(1) var image_sampler: sampler;\n"
    "\n"
    "struct VSOut {\n"
    "  @builtin(position) position: vec4<f32>,\n"
    "  @location(0) uv: vec2<f32>,\n"
    "  @location(1) alpha: f32,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(@location(0) position: vec2<f32>, @location(1) uv: vec2<f32>,\n"
    "           @location(2) alpha: f32) -> VSOut {\n"
    "  var out: VSOut;\n"
    "  out.position = vec4<f32>(position, 0.0, 1.0);\n"
    "  out.uv = uv;\n"
    "  out.alpha = alpha;\n"
    "  return out;\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VSOut) -> @location(0) vec4<f32> {\n"
    "  let c = textureSample(image_texture, image_sampler, in.uv);\n"
    "  return vec4<f32>(c.rgb, c.a * in.alpha);\n"
    "}\n";

/* Group composite. The layer texture holds premultiplied RGB (normal
 * SrcAlpha blending accumulated it over transparent black); the shader scales
 * rgb and alpha by the group opacity and the pipeline blends with
 * ONE / ONE_MINUS_SRC_ALPHA, applying the group alpha exactly once. */
static const char *kCompositeShaderWGSL =
    "@group(0) @binding(0) var layer_texture: texture_2d<f32>;\n"
    "@group(0) @binding(1) var layer_sampler: sampler;\n"
    "@group(0) @binding(2) var<uniform> params: vec4<f32>;\n"
    "\n"
    "struct VSOut {\n"
    "  @builtin(position) position: vec4<f32>,\n"
    "  @location(0) uv: vec2<f32>,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(@builtin(vertex_index) index: u32) -> VSOut {\n"
    "  var positions = array<vec2<f32>, 3>(\n"
    "    vec2<f32>(-1.0, 1.0), vec2<f32>(3.0, 1.0), vec2<f32>(-1.0, -3.0));\n"
    "  var uvs = array<vec2<f32>, 3>(\n"
    "    vec2<f32>(0.0, 0.0), vec2<f32>(2.0, 0.0), vec2<f32>(0.0, 2.0));\n"
    "  var out: VSOut;\n"
    "  out.position = vec4<f32>(positions[index], 0.0, 1.0);\n"
    "  out.uv = uvs[index];\n"
    "  return out;\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VSOut) -> @location(0) vec4<f32> {\n"
    "  let c = textureSample(layer_texture, layer_sampler, in.uv);\n"
    "  let opacity = params.x;\n"
    "  return vec4<f32>(c.rgb * opacity, c.a * opacity);\n"
    "}\n";

#endif /* WN_RENDERER_WGPU_SHADERS_H */
