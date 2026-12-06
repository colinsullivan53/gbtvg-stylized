// gfx_gl_post.h: GLSL of the present pass (scale, gamma), FXAA and the SMAA pass wrappers
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef GFX_GL_POST_H
#define GFX_GL_POST_H

// Box filter over the source footprint of each target pixel, so a supersampled EFB averages down.
static const char gl_present_fs[] =
"#version 330 core\n"
"uniform sampler2D src;\n"
"uniform vec4 srect;\n"    // source x, y, w, h in texels
"uniform vec4 drect;\n"    // target x, y, w, h in pixels
"uniform vec2 pp;\n"       // 1 / gamma, flip
"out vec4 o;\n"
"void main() {\n"
"  vec2 f = (gl_FragCoord.xy - drect.xy) / drect.zw;\n"
"  if (pp.y != 0.0) f.y = 1.0 - f.y;\n"
"  vec2 ts = vec2(textureSize(src, 0)), r = srect.zw / drect.zw, p = srect.xy + f * srect.zw;\n"
"  ivec2 n = clamp(ivec2(ceil(r - 0.01)), 1, 8);\n"
"  vec3 c = vec3(0.0);\n"
"  for (int j = 0; j < n.y; j++)\n"
"    for (int i = 0; i < n.x; i++)\n"
"      c += textureLod(src, (p + ((vec2(i, j) + 0.5) / vec2(n) - 0.5) * r) / ts, 0.0).rgb;\n"
"  c /= float(n.x * n.y);\n"
"  o = vec4(pow(c, vec3(pp.x)), 1.0);\n"
"}\n";

// FXAA: own code after the published algorithm (luma contrast, edge walk, sub-pixel blend).
static const char gl_fxaa_fs[] =
"#version 330 core\n"
"uniform sampler2D src;\n"
"out vec4 o;\n"
"vec2 rc;\n"
"float lum(vec2 p) { return dot(textureLod(src, p, 0.0).rgb, vec3(0.299, 0.587, 0.114)); }\n"
"float lo(vec2 p, float x, float y) { return lum(p + vec2(x, y) * rc); }\n"
"void main() {\n"
"  rc = 1.0 / vec2(textureSize(src, 0));\n"
"  vec2 uv = gl_FragCoord.xy * rc;\n"
"  vec3 cm = textureLod(src, uv, 0.0).rgb;\n"
"  float lm = dot(cm, vec3(0.299, 0.587, 0.114));\n"
"  float ln = lo(uv, 0.0, -1.0), ls = lo(uv, 0.0, 1.0), lw = lo(uv, -1.0, 0.0), le = lo(uv, 1.0, 0.0);\n"
"  float mn = min(lm, min(min(ln, ls), min(lw, le))), mx = max(lm, max(max(ln, ls), max(lw, le)));\n"
"  float range = mx - mn;\n"
"  if (range < max(0.0312, mx * 0.125)) { o = vec4(cm, 1.0); return; }\n"
"  float lnw = lo(uv, -1.0, -1.0), lne = lo(uv, 1.0, -1.0), lsw = lo(uv, -1.0, 1.0), lse = lo(uv, 1.0, 1.0);\n"
"  float sub = clamp(abs((2.0 * (ln + ls + lw + le) + lnw + lne + lsw + lse) / 12.0 - lm) / range, 0.0, 1.0);\n"
"  sub = smoothstep(0.0, 1.0, sub);\n"
"  sub = sub * sub * 0.75;\n"
"  float eh = abs(lnw + lne - 2.0 * ln) + 2.0 * abs(lw + le - 2.0 * lm) + abs(lsw + lse - 2.0 * ls);\n"
"  float ev = abs(lnw + lsw - 2.0 * lw) + 2.0 * abs(ln + ls - 2.0 * lm) + abs(lne + lse - 2.0 * le);\n"
"  bool hz = eh >= ev;\n"
"  float l1 = hz ? ln : lw, l2 = hz ? ls : le, g1 = abs(l1 - lm), g2 = abs(l2 - lm);\n"
"  float st = hz ? rc.y : rc.x, ll, gr;\n"
"  if (g1 >= g2) { st = -st; ll = 0.5 * (l1 + lm); gr = g1; } else { ll = 0.5 * (l2 + lm); gr = g2; }\n"
"  vec2 e = uv, dir = hz ? vec2(rc.x, 0.0) : vec2(0.0, rc.y);\n"
"  if (hz) e.y += 0.5 * st; else e.x += 0.5 * st;\n"
"  float th = gr * 0.25;\n"
"  vec2 p1 = e - dir, p2 = e + dir;\n"
"  float d1 = lum(p1) - ll, d2 = lum(p2) - ll;\n"
"  bool r1 = abs(d1) >= th, r2 = abs(d2) >= th;\n"
"  const float stp[10] = float[10](1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);\n"
"  for (int i = 0; i < 10 && !(r1 && r2); i++) {\n"
"    if (!r1) { p1 -= dir * stp[i]; d1 = lum(p1) - ll; r1 = abs(d1) >= th; }\n"
"    if (!r2) { p2 += dir * stp[i]; d2 = lum(p2) - ll; r2 = abs(d2) >= th; }\n"
"  }\n"
"  float a = hz ? uv.x - p1.x : uv.y - p1.y, b = hz ? p2.x - uv.x : p2.y - uv.y;\n"
"  bool near1 = a < b;\n"
"  float off = 0.5 - min(a, b) / (a + b);\n"
"  if (((near1 ? d1 : d2) < 0.0) == (lm < ll)) off = 0.0;\n"
"  off = max(off, sub);\n"
"  if (hz) uv.y += off * st; else uv.x += off * st;\n"
"  o = vec4(textureLod(src, uv, 0.0).rgb, 1.0);\n"
"}\n";

// SMAA passes: prefix, then smaa_src, then one of the mains. PASS selects the pass.
static const char gl_smaa_vs_pre[] =
"#version 330 core\n"
"#define SMAA_GLSL_3 1\n"
"#define SMAA_PRESET_HIGH 1\n"
"#define SMAA_RT_METRICS rtm\n"
"#define SMAA_INCLUDE_PS 0\n"
"uniform vec4 rtm;\n";

static const char gl_smaa_fs_pre[] =
"#version 330 core\n"
"#define SMAA_GLSL_3 1\n"
"#define SMAA_PRESET_HIGH 1\n"
"#define SMAA_RT_METRICS rtm\n"
"#define SMAA_INCLUDE_VS 0\n"
"uniform vec4 rtm;\n";

static const char gl_smaa_vs_main[] =
"out vec2 v_uv;\n"
"out vec2 v_pix;\n"
"out vec4 v_off[3];\n"
"void main() {\n"
"  vec2 p = vec2(float((gl_VertexID & 1) * 4 - 1), float((gl_VertexID & 2) * 2 - 1));\n"
"  v_uv = p * 0.5 + 0.5;\n"
"  v_pix = vec2(0.0);\n"
"#if PASS == 0\n"
"  SMAAEdgeDetectionVS(v_uv, v_off);\n"
"#elif PASS == 1\n"
"  SMAABlendingWeightCalculationVS(v_uv, v_pix, v_off);\n"
"#else\n"
"  SMAANeighborhoodBlendingVS(v_uv, v_off[0]);\n"
"  v_off[1] = v_off[2] = vec4(0.0);\n"
"#endif\n"
"  gl_Position = vec4(p, 0.0, 1.0);\n"
"}\n";

static const char gl_smaa_fs_main[] =
"in vec2 v_uv;\n"
"in vec2 v_pix;\n"
"in vec4 v_off[3];\n"
"uniform sampler2D tex0, tex1, tex2;\n"
"out vec4 o;\n"
"void main() {\n"
"#if PASS == 0\n"
"  o = vec4(SMAALumaEdgeDetectionPS(v_uv, v_off, tex0), 0.0, 0.0);\n"
"#elif PASS == 1\n"
"  o = SMAABlendingWeightCalculationPS(v_uv, v_pix, v_off, tex0, tex1, tex2, vec4(0.0));\n"
"#else\n"
"  o = SMAANeighborhoodBlendingPS(v_uv, v_off[0], tex0, tex1);\n"
"#endif\n"
"}\n";

#endif
