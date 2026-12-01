/*
 * pipelines.c - HLSL sources and pipeline state objects.
 *
 * Private to renderer/d3d11: no D3D11 type or helper crosses wn_renderer.h.
 */
#include "internal.h"

/* ----------------------------------------------------------------- shaders */

static const char *kSolidShader =
    "struct VSIn {\n"
    "  float2 pos : POSITION;\n"
    "  float4 color : COLOR0;\n"
    "};\n"
    "struct VSOut {\n"
    "  float4 pos : SV_Position;\n"
    "  float4 color : COLOR0;\n"
    "};\n"
    "VSOut vs_main(VSIn input) {\n"
    "  VSOut output;\n"
    "  output.pos = float4(input.pos, 0.0, 1.0);\n"
    "  output.color = input.color;\n"
    "  return output;\n"
    "}\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  return input.color;\n"
    "}\n";

/* Rounded shapes: the quad covers the whole rect and the pixel shader keeps
 * the analytic rounded-box edge. Corner AA is 1 px wide and driven by fwidth,
 * but only inside the corner quadrant (q.x > 0 && q.y > 0): the straight
 * edges keep the exact pixel-center rule the rasterizer applied to the old
 * tessellated polygon, so a fill only changes at its corners. A ring uses
 * abs(sd) - half_width around the box inset by half_width. */
static const char *kShapeShader =
    "struct VSIn {\n"
    "  float2 pos : POSITION;\n"
    "  float4 color : COLOR0;\n"
    "  float4 rect : TEXCOORD0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "struct VSOut {\n"
    "  float4 pos : SV_Position;\n"
    "  float4 color : COLOR0;\n"
    "  float4 rect : TEXCOORD0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "VSOut vs_main(VSIn input) {\n"
    "  VSOut output;\n"
    "  output.pos = float4(input.pos, 0.0, 1.0);\n"
    "  output.color = input.color;\n"
    "  output.rect = input.rect;\n"
    "  output.params = input.params;\n"
    "  return output;\n"
    "}\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float2 half_size = (input.rect.zw - input.rect.xy) * 0.5;\n"
    "  float2 center = input.rect.xy + half_size;\n"
    "  float2 p = input.pos.xy - center;\n"
    "  float radius = input.params.x;\n"
    "  float half_width = input.params.y;\n"
    "  float aa = input.params.z;\n"
    "  bool ring = input.params.w > 1.5;\n"
    "  float2 b = half_size;\n"
    "  float r = radius;\n"
    "  if (ring) { b -= half_width; r -= half_width; }\n"
    "  r = max(r, 0.0);\n"
    "  float2 q = abs(p) - b + r;\n"
    "  float sd = min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;\n"
    "  float d = ring ? abs(sd) - half_width : sd;\n"
    "  float coverage;\n"
    "  if (aa > 0.0 && q.x > 0.0 && q.y > 0.0) {\n"
    "    float w = max(fwidth(d), 1e-5) * aa;\n"
    "    coverage = 1.0 - smoothstep(-0.5 * w, 0.5 * w, d);\n"
    "  } else {\n"
    "    coverage = d <= 0.0 ? 1.0 : 0.0;\n"
    "  }\n"
    "  return float4(input.color.rgb, input.color.a * coverage);\n"
    "}\n";

/* Blob v10 gradients. The quad, the `rect`/`params` SDF block and the
 * edge AA are exactly the rounded-shape pass (this shader is linked against
 * the shape VS and input layout), so only the fill evaluation is new.
 *
 * The gradient axis travels in pixel-normalised box terms:
 *   linear: t = 0.5 + dot(uv - 0.5, axis.xy)
 *   radial: t = length((uv - axis.xy) / axis.zw)
 * CSS interpolates in sRGB by default, so the stop colours stay straight
 * sRGB and are premultiplied only for the lerp (no dark fringe around a
 * transparent stop). The result is straight alpha for the SrcAlpha blend. */
static const char *kGradientShader =
    "cbuffer GradientParams : register(b0) {\n"
    "  float4 g_params;   /* x kind (1 linear, 2 radial), y stop count, z repeating */\n"
    "  float4 g_axis;\n"
    "  float4 g_stop_pos[8];\n"
    "  float4 g_stop_rgba[8];\n"
    "};\n"
    "struct VSIn {\n"
    "  float2 pos : POSITION;\n"
    "  float4 color : COLOR0;\n"
    "  float4 rect : TEXCOORD0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "struct VSOut {\n"
    "  float4 pos : SV_Position;\n"
    "  float4 color : COLOR0;\n"
    "  float4 rect : TEXCOORD0;\n"
    "  float4 params : TEXCOORD1;\n"
    "};\n"
    "float4 sample_stops(float t) {\n"
    "  int count = (int)g_params.y;\n"
    "  if (t <= g_stop_pos[0].x) { return g_stop_rgba[0]; }\n"
    "  if (t >= g_stop_pos[count - 1].x) { return g_stop_rgba[count - 1]; }\n"
    "  float4 result = g_stop_rgba[0];\n"
    "  for (int i = 1; i < 8; ++i) {\n"
    "    if (i >= count) { break; }\n"
    "    float p0 = g_stop_pos[i - 1].x;\n"
    "    float p1 = g_stop_pos[i].x;\n"
    "    if (t >= p0 && t <= p1) {\n"
    "      float f = saturate((t - p0) / max(p1 - p0, 1e-5));\n"
    "      float4 a = g_stop_rgba[i - 1];\n"
    "      float4 b = g_stop_rgba[i];\n"
    "      float4 pa = float4(a.rgb * a.a, a.a);\n"
    "      float4 pb = float4(b.rgb * b.a, b.a);\n"
    "      float4 pc = lerp(pa, pb, f);\n"
    "      result = float4(pc.rgb / max(pc.a, 1e-5), pc.a);\n"
    "    }\n"
    "  }\n"
    "  return result;\n"
    "}\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float2 half_size = (input.rect.zw - input.rect.xy) * 0.5;\n"
    "  float2 center = input.rect.xy + half_size;\n"
    "  float2 p = input.pos.xy - center;\n"
    "  float2 b = half_size;\n"
    "  float r = max(input.params.x, 0.0);\n"
    "  float2 q = abs(p) - b + r;\n"
    "  float sd = min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;\n"
    "  float coverage;\n"
    "  if (input.params.z > 0.0 && q.x > 0.0 && q.y > 0.0) {\n"
    "    float w = max(fwidth(sd), 1e-5) * input.params.z;\n"
    "    coverage = 1.0 - smoothstep(-0.5 * w, 0.5 * w, sd);\n"
    "  } else {\n"
    "    coverage = sd <= 0.0 ? 1.0 : 0.0;\n"
    "  }\n"
    "  float2 size = max(input.rect.zw - input.rect.xy, float2(1e-5, 1e-5));\n"
    "  float2 uv = (input.pos.xy - input.rect.xy) / size;\n"
    "  float t;\n"
    "  if (g_params.x > 1.5) {\n"
    "    float2 d = (uv - g_axis.xy) / max(g_axis.zw, float2(1e-5, 1e-5));\n"
    "    t = length(d);\n"
    "  } else {\n"
    "    t = 0.5 + dot(uv - 0.5, g_axis.xy);\n"
    "  }\n"
    "  if (g_params.z > 0.5) {\n"
    "    t = t - floor(t);\n"
    "  } else {\n"
    "    t = saturate(t);\n"
    "  }\n"
    "  float4 c = sample_stops(t);\n"
    "  return float4(c.rgb, c.a * coverage * input.color.a);\n"
    "}\n";

static const char *kTextShader =
    "Texture2D atlas_texture : register(t0);\n"
    "SamplerState atlas_sampler : register(s0);\n"
    "struct VSIn {\n"
    "  float2 pos : POSITION;\n"
    "  float2 uv : TEXCOORD0;\n"
    "  float4 color : COLOR0;\n"
    "};\n"
    "struct VSOut {\n"
    "  float4 pos : SV_Position;\n"
    "  float2 uv : TEXCOORD0;\n"
    "  float4 color : COLOR0;\n"
    "};\n"
    "VSOut vs_main(VSIn input) {\n"
    "  VSOut output;\n"
    "  output.pos = float4(input.pos, 0.0, 1.0);\n"
    "  output.uv = input.uv;\n"
    "  output.color = input.color;\n"
    "  return output;\n"
    "}\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float coverage = atlas_texture.Sample(atlas_sampler, input.uv).r;\n"
    "  return float4(input.color.rgb, input.color.a * coverage);\n"
    "}\n";

static const char *kImageShader =
    "Texture2D image_texture : register(t0);\n"
    "SamplerState image_sampler : register(s0);\n"
    "struct VSIn {\n"
    "  float2 pos : POSITION;\n"
    "  float2 uv : TEXCOORD0;\n"
    "  float alpha : TEXCOORD1;\n"
    "};\n"
    "struct VSOut {\n"
    "  float4 pos : SV_Position;\n"
    "  float2 uv : TEXCOORD0;\n"
    "  float alpha : TEXCOORD1;\n"
    "};\n"
    "VSOut vs_main(VSIn input) {\n"
    "  VSOut output;\n"
    "  output.pos = float4(input.pos, 0.0, 1.0);\n"
    "  output.uv = input.uv;\n"
    "  output.alpha = input.alpha;\n"
    "  return output;\n"
    "}\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float4 c = image_texture.Sample(image_sampler, input.uv);\n"
    "  return float4(c.rgb, c.a * input.alpha);\n"
    "}\n";

/* Video shaders (E5c). The quad still carries display-space UVs; the
 * shader applies the container rotation and the visible/texture crop, then
 * either samples RGBA/BGRA directly or converts YUV with a per-draw matrix.
 * Video is opaque: the source alpha byte (undefined in MF RGB32) is ignored
 * and only the vertex opacity multiplies the output. */
#define WN_VIDEO_VS \
    "struct VSIn {\n" \
    "  float2 pos : POSITION;\n" \
    "  float2 uv : TEXCOORD0;\n" \
    "  float alpha : TEXCOORD1;\n" \
    "};\n" \
    "struct VSOut {\n" \
    "  float4 pos : SV_Position;\n" \
    "  float2 uv : TEXCOORD0;\n" \
    "  float alpha : TEXCOORD1;\n" \
    "};\n" \
    "VSOut vs_main(VSIn input) {\n" \
    "  VSOut output;\n" \
    "  output.pos = float4(input.pos, 0.0, 1.0);\n" \
    "  output.uv = input.uv;\n" \
    "  output.alpha = input.alpha;\n" \
    "  return output;\n" \
    "}\n" \
    "float2 video_rotate(float2 uv, float r) {\n" \
    "  if (r < 0.5) return uv;\n" \
    "  if (r < 1.5) return float2(uv.y, 1.0 - uv.x);\n" \
    "  if (r < 2.5) return float2(1.0 - uv.x, 1.0 - uv.y);\n" \
    "  return float2(1.0 - uv.y, uv.x);\n" \
    "}\n"

static const char *kVideoParams =
    "cbuffer VideoParams : register(b0) {\n"
    "  float4 row_r;\n"
    "  float4 row_g;\n"
    "  float4 row_b;\n"
    "  float4 params;   /* y_off, c_off, sample_scale, rotation 0..3 */\n"
    "  float4 uv_scale; /* visible / texture size */\n"
    "};\n";

static const char *kVideoRgbaShader =
    WN_VIDEO_VS
    "Texture2D video_texture : register(t0);\n"
    "SamplerState video_sampler : register(s0);\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float2 uv = video_rotate(input.uv, params.w) * uv_scale.xy;\n"
    "  float4 c = video_texture.Sample(video_sampler, uv);\n"
    "  return float4(c.rgb, input.alpha);\n"
    "}\n";

static const char *kVideoYuvShader =
    WN_VIDEO_VS
    "Texture2D video_y_texture : register(t0);\n"
    "Texture2D video_uv_texture : register(t1);\n"
    "SamplerState video_sampler : register(s0);\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float2 uv = video_rotate(input.uv, params.w) * uv_scale.xy;\n"
    "  float s = params.z;\n"
    "  float yv = video_y_texture.Sample(video_sampler, uv).r * s - params.x;\n"
    "  float2 cv = video_uv_texture.Sample(video_sampler, uv).rg * s -\n"
    "              params.y;\n"
    "  float3 yuv = float3(yv, cv.x, cv.y);\n"
    "  float3 rgb = float3(dot(yuv, row_r.xyz), dot(yuv, row_g.xyz),\n"
    "                      dot(yuv, row_b.xyz));\n"
    "  return float4(saturate(rgb), input.alpha);\n"
    "}\n";

static char g_video_shader_source[8192];

static const char *video_shader_source(const char *body)
{
    snprintf(g_video_shader_source, sizeof(g_video_shader_source), "%s%s", kVideoParams, body);
    return g_video_shader_source;
}

/* Group-layer composite: the layer texture already holds premultiplied RGB
 * (normal SrcAlpha blending accumulated it over transparent black), so the
 * shader scales rgb and alpha by the group opacity and the composite blend is
 * ONE / INV_SRC_ALPHA. That applies the group alpha exactly once. */
static const char *kCompositeShader =
    "cbuffer LayerParams : register(b0) { float layer_opacity; };\n"
    "Texture2D layer_texture : register(t0);\n"
    "SamplerState layer_sampler : register(s0);\n"
    "struct VSOut {\n"
    "  float4 pos : SV_Position;\n"
    "  float2 uv : TEXCOORD0;\n"
    "};\n"
    "VSOut vs_main(uint id : SV_VertexID) {\n"
    "  VSOut output;\n"
    "  float2 p = float2((float)((id << 1) & 2), (float)(id & 2));\n"
    "  output.pos = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);\n"
    "  output.uv = p;\n"
    "  return output;\n"
    "}\n"
    "float4 ps_main(VSOut input) : SV_Target {\n"
    "  float4 c = layer_texture.Sample(layer_sampler, input.uv);\n"
    "  return float4(c.rgb * layer_opacity, c.a * layer_opacity);\n"
    "}\n";

static ID3DBlob *compile_shader(WnD3D11 *gpu, const char *source, const char *entry,
                               const char *target)
{
    ID3DBlob *code = NULL;
    ID3DBlob *errors = NULL;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = D3DCompile(source, (SIZE_T)strlen(source), "wn_renderer_d3d11.hlsl",
                            NULL, NULL, entry, target, flags, 0, &code, &errors);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "D3DCompile(%s/%s) failed (hr=0x%08lX): %s", entry, target,
                  (unsigned long)hr,
                  errors != NULL ? (const char *)errors->lpVtbl->GetBufferPointer(errors)
                                 : "(no compiler message)");
        if (errors != NULL) {
            errors->lpVtbl->Release(errors);
        }
        return NULL;
    }
    if (errors != NULL) {
        errors->lpVtbl->Release(errors);
    }
    return code;
}

static int create_pipeline(WnD3D11 *gpu, const char *source,
                           const D3D11_INPUT_ELEMENT_DESC *elements, UINT element_count,
                           ID3D11VertexShader **vs, ID3D11PixelShader **ps,
                           ID3D11InputLayout **layout)
{
    ID3DBlob *vs_code;
    ID3DBlob *ps_code;
    const char *vs_target = gpu->feature_level >= D3D_FEATURE_LEVEL_11_0 ? "vs_5_0"
                                                                        : "vs_4_0";
    const char *ps_target = gpu->feature_level >= D3D_FEATURE_LEVEL_11_0 ? "ps_5_0"
                                                                        : "ps_4_0";
    HRESULT hr;

    vs_code = compile_shader(gpu, source, "vs_main", vs_target);
    if (vs_code == NULL) {
        return 1;
    }
    ps_code = compile_shader(gpu, source, "ps_main", ps_target);
    if (ps_code == NULL) {
        vs_code->lpVtbl->Release(vs_code);
        return 1;
    }
    hr = gpu->device->lpVtbl->CreateVertexShader(gpu->device,
                                                 vs_code->lpVtbl->GetBufferPointer(vs_code),
                                                 vs_code->lpVtbl->GetBufferSize(vs_code),
                                                 NULL, vs);
    if (SUCCEEDED(hr)) {
        hr = gpu->device->lpVtbl->CreateInputLayout(gpu->device, elements, element_count,
                                                    vs_code->lpVtbl->GetBufferPointer(vs_code),
                                                    vs_code->lpVtbl->GetBufferSize(vs_code),
                                                    layout);
    }
    if (SUCCEEDED(hr)) {
        hr = gpu->device->lpVtbl->CreatePixelShader(gpu->device,
                                                    ps_code->lpVtbl->GetBufferPointer(ps_code),
                                                    ps_code->lpVtbl->GetBufferSize(ps_code),
                                                    NULL, ps);
    }
    vs_code->lpVtbl->Release(vs_code);
    ps_code->lpVtbl->Release(ps_code);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "pipeline creation failed (hr=0x%08lX)", (unsigned long)hr);
        return 1;
    }
    return 0;
}

static int create_pixel_shader(WnD3D11 *gpu, const char *source,
                               ID3D11PixelShader **ps)
{
    const char *target = gpu->feature_level >= D3D_FEATURE_LEVEL_11_0 ? "ps_5_0"
                                                                     : "ps_4_0";
    ID3DBlob *code = compile_shader(gpu, source, "ps_main", target);
    HRESULT hr;
    if (code == NULL) {
        return 1;
    }
    hr = gpu->device->lpVtbl->CreatePixelShader(
        gpu->device, code->lpVtbl->GetBufferPointer(code),
        code->lpVtbl->GetBufferSize(code), NULL, ps);
    code->lpVtbl->Release(code);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "CreatePixelShader failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    return 0;
}

static int create_composite_pipeline(WnD3D11 *gpu)
{
    ID3DBlob *vs_code;
    ID3DBlob *ps_code;
    const char *vs_target = gpu->feature_level >= D3D_FEATURE_LEVEL_11_0 ? "vs_5_0"
                                                                        : "vs_4_0";
    const char *ps_target = gpu->feature_level >= D3D_FEATURE_LEVEL_11_0 ? "ps_5_0"
                                                                        : "ps_4_0";
    HRESULT hr;
    vs_code = compile_shader(gpu, kCompositeShader, "vs_main", vs_target);
    if (vs_code == NULL) {
        return 1;
    }
    ps_code = compile_shader(gpu, kCompositeShader, "ps_main", ps_target);
    if (ps_code == NULL) {
        vs_code->lpVtbl->Release(vs_code);
        return 1;
    }
    hr = gpu->device->lpVtbl->CreateVertexShader(
        gpu->device, vs_code->lpVtbl->GetBufferPointer(vs_code),
        vs_code->lpVtbl->GetBufferSize(vs_code), NULL, &gpu->composite_vs);
    if (SUCCEEDED(hr)) {
        hr = gpu->device->lpVtbl->CreatePixelShader(
            gpu->device, ps_code->lpVtbl->GetBufferPointer(ps_code),
            ps_code->lpVtbl->GetBufferSize(ps_code), NULL, &gpu->composite_ps);
    }
    vs_code->lpVtbl->Release(vs_code);
    ps_code->lpVtbl->Release(ps_code);
    if (FAILED(hr)) {
        wn_d3d11_set_error(gpu, "composite pipeline creation failed (hr=0x%08lX)",
                  (unsigned long)hr);
        return 1;
    }
    return 0;
}

int wn_d3d11_create_pipelines(WnD3D11 *gpu)
{
    static const D3D11_INPUT_ELEMENT_DESC solid_elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    /* Same stride as a solid vertex; the SDF block rides behind the color. */
    static const D3D11_INPUT_ELEMENT_DESC shape_elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    static const D3D11_INPUT_ELEMENT_DESC text_elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    static const D3D11_INPUT_ELEMENT_DESC image_elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };

    if (create_pipeline(gpu, kSolidShader, solid_elements,
                        (UINT)(sizeof(solid_elements) / sizeof(solid_elements[0])),
                        &gpu->solid_vs, &gpu->solid_ps, &gpu->solid_layout) != 0) {
        return 1;
    }
    if (create_pipeline(gpu, kShapeShader, shape_elements,
                        (UINT)(sizeof(shape_elements) / sizeof(shape_elements[0])),
                        &gpu->shape_vs, &gpu->shape_ps, &gpu->shape_layout) != 0) {
        return 1;
    }
    /* Gradients reuse the shape VS/layout (same vertex signature) and only
     * replace the pixel shader; the per-quad stops live in the constant
     * buffer created by device.c. */
    if (create_pixel_shader(gpu, kGradientShader, &gpu->gradient_ps) != 0) {
        return 1;
    }
    if (create_pipeline(gpu, kTextShader, text_elements,
                        (UINT)(sizeof(text_elements) / sizeof(text_elements[0])),
                        &gpu->text_vs, &gpu->text_ps, &gpu->text_layout) != 0) {
        return 1;
    }
    if (create_pipeline(gpu, kImageShader, image_elements,
                        (UINT)(sizeof(image_elements) / sizeof(image_elements[0])),
                        &gpu->image_vs, &gpu->image_ps, &gpu->image_layout) != 0) {
        return 1;
    }
    /* RGBA video shares the image vertex layout; the YUV pixel shader is
     * compiled separately and reuses the same VS/layout. */
    if (create_pipeline(gpu, video_shader_source(kVideoRgbaShader),
                        image_elements,
                        (UINT)(sizeof(image_elements) / sizeof(image_elements[0])),
                        &gpu->video_vs, &gpu->video_rgba_ps,
                        &gpu->video_layout) != 0) {
        return 1;
    }
    if (create_pixel_shader(gpu, video_shader_source(kVideoYuvShader),
                            &gpu->video_yuv_ps) != 0) {
        return 1;
    }
    return create_composite_pipeline(gpu);
}
