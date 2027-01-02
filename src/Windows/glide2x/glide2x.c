/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* glide2x.dll for TheoryCraftOS: 3dfx's Glide 2.43 for Voodoo Graphics, as a user-mode library over this system's Direct3D 9 (d3d9.dll ->
 * d3d12.dll -> Dxgkrnl; docs/Glide.md).
 *
 * Glide's Voodoo is a fixed pipeline with a FBI (the pixel unit: its own colour and alpha combiners, alpha test, chroma key, depth test, alpha
 * blending) in front of the framebuffer and two TMUs (texture units, each with its own texture memory, filter, clamp and combine unit).
 * Direct3D 9's vertex stage takes the soundings Glide's vertices already are - pixels with 1/w (XYZRHW) and colours in 0..1 - and our pixel
 * shader 2.0 is made from the combiner state (the TMU combine chain then the FBI colour and alpha combiners and the chroma key); Direct3D 9
 * adds the alpha test and the fog to its end, and its depth test, masks, alpha blend and scissor do the rest. Textures are converted from each
 * Voodoo format to A8R8G8B8 when they are uploaded, with the palette of their TMU for P8 and AP88, and cached until their contents or palette
 * change. No function is a stub: what a Voodoo has is done on the GPU, and what it does not have (PCI configuration, MTRRs, the video mode)
 * says so the way Glide does (FXFALSE, zero addresses, no error callback unless fatal). */
#define CINTERFACE
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "../dxcommon.h"
#include <stddef.h>
#include <d3d9.h>
#define FX_ENTRY
#include "glide2x.h"
#include "glide_core.h"

#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wcast-function-type"

#include "../tcos_chkstk.h"

#define GLIDE_BUILD "2.43.00"
#define GLIDE_D3D_SDK 32u
#define GLIDE_TEX_ENTRIES 64
#define GLIDE_D3D_FVF (D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX3)
#define GLIDE_ONE 0xFFu

/* ---- state ------------------------------------------------------------------------------------------------------------------------------- */

typedef struct GlideLevel {
  FxBool valid;
  FxU8 *data;          /* raw texels, as downloaded (copied), host byte order for 16-bit */
  int width, height;
} GlideLevel;

typedef struct GlideTexEntry {
  FxBool used;
  FxU32 startAddress;
  GrTexInfo info;      /* smallLod, largeLod, aspectRatio, format; data unused */
  FxU32 evenOdd;
  GlideLevel level[9];
  FxBool dirty;
  IDirect3DTexture9 *d3dtex;
  FxU32 palette_generation;      /* the palette generation the D3D texture was made with */
} GlideTexEntry;

typedef struct GlideTmuState {
  GrTextureClampMode_t clamp_s, clamp_t;
  GrTextureFilterMode_t minfilter, magfilter;
  GrMipMapMode_t mmap;
  FxBool lodblend;
  float lodbias;
  int detail_bias;
  FxU8 detail_scale;
  float detail_max;
  GrCombineFunction_t rgb_func, alpha_func;
  GrCombineFactor_t rgb_factor, alpha_factor;
  FxBool rgb_invert, alpha_invert;
  GrNCCTable_t ncc;
  FxBool multibase;
  FxU32 multibase_addr[4];
  FxU32 multibase_evenodd[4];
  GrTexInfo multibase_info[4];
  FxBool has_source;
  FxU32 source_address;
  FxU32 source_evenodd;
  GrTexInfo source_info;
  GlideTexEntry entries[GLIDE_TEX_ENTRIES];
  GuTexPalette palette;
  GuNccTable ncc0, ncc1;
  FxU32 palette_generation;
  /* D3D texture bound at the last draw */
  FxBool has_bound;
  FxU32 bound_entry;
  IDirect3DTexture9 *bound_tex;
} GlideTmuState;

typedef struct GlideShaderKey {
  FxU8 color_func, color_factor, color_local, color_other, color_invert;
  FxU8 alpha_func, alpha_factor, alpha_local, alpha_other, alpha_invert;
  FxU8 tmu[2][6];      /* rgb_func, rgb_factor, rgb_invert, alpha_func, alpha_factor, alpha_invert */
  FxU8 tex_used, chroma;
} GlideShaderKey;

typedef struct GlideTmuSaved {
  GrTextureClampMode_t clamp_s, clamp_t;
  GrTextureFilterMode_t minfilter, magfilter;
  GrMipMapMode_t mmap;
  FxBool lodblend;
  float lodbias;
  int detail_bias;
  FxU8 detail_scale;
  float detail_max;
  GrCombineFunction_t rgb_func, alpha_func;
  GrCombineFactor_t rgb_factor, alpha_factor;
  FxBool rgb_invert, alpha_invert;
  GrNCCTable_t ncc;
  FxBool multibase;
  FxU32 multibase_addr[4];
  FxU32 multibase_evenodd[4];
  GrTexInfo multibase_info[4];
  FxBool has_source;
  FxU32 source_address;
  FxU32 source_evenodd;
  GrTexInfo source_info;
} GlideTmuSaved;

typedef struct GlideSavedState {
  GrOriginLocation_t origin;
  FxU8 render_buffer;
  GrCombineFunction_t color_func, alpha_func;
  GrCombineFactor_t color_factor, alpha_factor;
  GrCombineLocal_t color_local, alpha_local;
  GrCombineOther_t color_other, alpha_other;
  FxBool color_invert, alpha_invert;
  FxBool alpha_controls_itrgb;
  GrColor_t constant_color;
  float constant_rgba[4];
  GrAlphaBlendFnc_t blend_rgb_sf, blend_rgb_df, blend_a_sf, blend_a_df;
  GrCmpFnc_t alpha_func_cmp;
  GrAlpha_t alpha_ref;
  GrChromakeyMode_t chroma_mode;
  GrColor_t chroma_value;
  FxU32 clip_x0, clip_y0, clip_x1, clip_y1;
  FxBool color_mask_rgb, color_mask_alpha;
  GrCullMode_t cull;
  FxI32 depth_bias;
  GrCmpFnc_t depth_func;
  GrDepthBufferMode_t depth_mode;
  FxBool depth_mask;
  GrDitherMode_t dither;
  GrColor_t fog_color;
  GrFogMode_t fog_mode;
  GrFog_t fog_table[GR_FOG_TABLE_SIZE];
  float gamma;
  FxBool rgb_write_swizzle_bytes, rgb_write_swap_words;
  GrColorFormat_t lfb_color_format;
  GrLfbWriteMode_t lfb_write_mode;
  GrLfbBypassMode_t lfb_bypass;
  GrOriginLocation_t lfb_origin;
  FxU8 lfb_const_alpha;
  FxU16 lfb_const_depth;
  FxU32 hint_stw, hint_fifo;
  GlideTmuSaved tmu[2];
} GlideSavedState;

_Static_assert(sizeof(GlideSavedState) <= sizeof(GrState), "GrState too small for GlideSavedState");

typedef struct GlideState {
  FxBool initialized, open;
  int current_sst;
  FxU32 hwnd, own_window;
  FxU32 width, height;
  GrOriginLocation_t origin;
  int nColBuffers, nAuxBuffers;
  GrColorFormat_t colorFormat;
  FxU8 render_buffer;
  /* D3D */
  HMODULE d3d9_module;
  IDirect3D9 *d3d;
  IDirect3DDevice9 *dev;
  IDirect3DSurface9 *readback;    /* system-memory surface for LFB reads */
  IDirect3DTexture9 *white;
  FxU32 width_readback, height_readback;
  /* FBI combiner and effects */
  GrCombineFunction_t color_func, alpha_func;
  GrCombineFactor_t color_factor, alpha_factor;
  GrCombineLocal_t color_local, alpha_local;
  GrCombineOther_t color_other, alpha_other;
  FxBool color_invert, alpha_invert;
  FxBool alpha_controls_itrgb;
  GrColor_t constant_color;
  float constant_rgba[4];
  GrAlphaBlendFnc_t blend_rgb_sf, blend_rgb_df, blend_a_sf, blend_a_df;
  GrCmpFnc_t alpha_func_cmp;
  GrAlpha_t alpha_ref;
  GrChromakeyMode_t chroma_mode;
  GrColor_t chroma_value;
  FxU32 clip_x0, clip_y0, clip_x1, clip_y1;
  FxBool color_mask_rgb, color_mask_alpha;
  GrCullMode_t cull;
  FxI32 depth_bias;
  GrCmpFnc_t depth_func;
  GrDepthBufferMode_t depth_mode;
  FxBool depth_mask;
  GrDitherMode_t dither;
  GrColor_t fog_color;
  GrFogMode_t fog_mode;
  GrFog_t fog_table[GR_FOG_TABLE_SIZE];
  float gamma;
  FxBool rgb_write_swizzle_bytes, rgb_write_swap_words;
  GrColorFormat_t lfb_color_format;
  GrLfbWriteMode_t lfb_write_mode;
  GrLfbBypassMode_t lfb_bypass;
  GrOriginLocation_t lfb_origin;
  FxU8 lfb_const_alpha;
  FxU16 lfb_const_depth;
  FxU32 hint_stw, hint_fifo;
  /* stats */
  GrSstPerfStats_t perf;
  FxU32 tris_processed, tris_drawn;
  /* shader */
  IDirect3DPixelShader9 *shader;
  GlideShaderKey shader_key;
  FxBool shader_valid;
  /* draw */
  FxU32 draw_calls;
  FxBool swapped;
  GrErrorCallbackFnc_t error_cb;
  GlideTmuState tmu[2];
} GlideState;

static GlideState g;
static HINSTANCE g_module;
static const float k_zero4[4] = {0, 0, 0, 0};

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  (void)reserved;
  if (reason == DLL_PROCESS_ATTACH) g_module = instance;
  return TRUE;
}

/* ---- error callback ---------------------------------------------------------------------------------------------------------------------- */

static void glide_error(const char *text, FxBool fatal) {
  if (g.error_cb) g.error_cb(text, fatal);
}

/* ---- D3D helpers ------------------------------------------------------------------------------------------------------------------------- */

static void glide_set_rs(D3DRENDERSTATETYPE state, DWORD value) {
  if (g.dev) IDirect3DDevice9_SetRenderState(g.dev, state, value);
}
static void glide_set_tex(DWORD stage, IDirect3DTexture9 *tex) {
  if (g.dev) IDirect3DDevice9_SetTexture(g.dev, stage, (IDirect3DBaseTexture9 *)tex);
}
static void glide_set_sampler(DWORD stage, D3DSAMPLERSTATETYPE state, DWORD value) {
  if (g.dev) IDirect3DDevice9_SetSamplerState(g.dev, stage, state, value);
}

static D3DBLEND glide_blend(GrAlphaBlendFnc_t fnc, int is_dest) {
  switch (fnc) {
    case GR_BLEND_ZERO: return D3DBLEND_ZERO;
    case GR_BLEND_SRC_ALPHA: return D3DBLEND_SRCALPHA;
    case GR_BLEND_SRC_COLOR: return is_dest ? D3DBLEND_DESTCOLOR : D3DBLEND_SRCCOLOR;
    case GR_BLEND_DST_ALPHA: return D3DBLEND_DESTALPHA;
    case GR_BLEND_ONE: return D3DBLEND_ONE;
    case GR_BLEND_ONE_MINUS_SRC_ALPHA: return D3DBLEND_INVSRCALPHA;
    case GR_BLEND_ONE_MINUS_SRC_COLOR: return is_dest ? D3DBLEND_INVDESTCOLOR : D3DBLEND_INVSRCCOLOR;
    case GR_BLEND_ONE_MINUS_DST_ALPHA: return D3DBLEND_INVDESTALPHA;
    case GR_BLEND_ALPHA_SATURATE: return D3DBLEND_SRCALPHASAT;
    default: return is_dest ? D3DBLEND_ZERO : D3DBLEND_ONE;
  }
}
static D3DCMPFUNC glide_cmp(GrCmpFnc_t c) {
  switch (c) {
    case GR_CMP_NEVER: return D3DCMP_NEVER;
    case GR_CMP_LESS: return D3DCMP_LESS;
    case GR_CMP_EQUAL: return D3DCMP_EQUAL;
    case GR_CMP_LEQUAL: return D3DCMP_LESSEQUAL;
    case GR_CMP_GREATER: return D3DCMP_GREATER;
    case GR_CMP_NOTEQUAL: return D3DCMP_NOTEQUAL;
    case GR_CMP_GEQUAL: return D3DCMP_GREATEREQUAL;
    default: return D3DCMP_ALWAYS;
  }
}

/* Converts a Glide depth clear value to Direct3D 9's 0..1 (Z mode: the 16-bit value itself; W mode: the reciprocal). */
static float glide_clear_depth(FxU16 depth) {
  if (g.depth_mode == GR_DEPTHBUFFER_WBUFFER || g.depth_mode == GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS) {
    if (depth == 0xFFFF) return 0.0f;
    return depth ? 65535.0f / (float)depth / 65535.0f : 1.0f;
  }
  return (float)depth / 65535.0f;
}

/* ---- pixel shader ------------------------------------------------------------------------------------------------------------------------ */

enum { GS_I_MOV = 1, GS_I_ADD = 2, GS_I_SUB = 3, GS_I_MAD = 4, GS_I_MUL = 5, GS_I_DP3 = 8, GS_I_LRP = 18, GS_I_DCL = 31, GS_I_TEXKILL = 65,
       GS_I_TEXLD = 66, GS_I_DEF = 81, GS_I_CMP = 88 };
enum { GS_T_TEMP = 0, GS_T_INPUT = 1, GS_T_CONST = 2, GS_T_COORD = 3, GS_T_COLOUR_OUT = 8, GS_T_SAMPLER = 10 };
#define GS_XYZW 0xE4u
#define GS_WWWW 0xFFu
#define GS_ONE 0x55u
#define GS_ZERO 0xFFu
#define GS_SWIZZLE(r, g, b, a) ((unsigned)(r) | ((unsigned)(g) << 2) | ((unsigned)(b) << 4) | ((unsigned)(a) << 6))

typedef struct GlideWriter { uint32_t *out; unsigned count, capacity; int failed; } GlideWriter;
typedef struct GlideSrc { unsigned type, number, swizzle; } GlideSrc;

static void sw_put(GlideWriter *w, uint32_t token) {
  if (w->count < w->capacity) w->out[w->count++] = token; else w->failed = 1;
}
static uint32_t sw_reg(unsigned type, unsigned number) { return 0x80000000u | ((type & 7u) << 28) | ((type & 0x18u) << 8) | number; }
static uint32_t sw_token(GlideSrc s) { return sw_reg(s.type, s.number) | (s.swizzle << 16); }
static GlideSrc sw_src(unsigned type, unsigned number, unsigned swizzle) { GlideSrc s; s.type = type; s.number = number; s.swizzle = swizzle; return s; }
static GlideSrc sw_temp(unsigned n) { return sw_src(GS_T_TEMP, n, GS_XYZW); }
static GlideSrc sw_num(unsigned swizzle) { return sw_src(GS_T_CONST, 1, swizzle); }
static GlideSrc sw_alpha(GlideSrc s) { return sw_src(s.type, s.number, ((s.swizzle >> 6) & 3u) * 0x55u); }
static void sw_instr(GlideWriter *w, unsigned op, unsigned number, unsigned mask, int saturate, unsigned sources, GlideSrc a, GlideSrc b, GlideSrc c) {
  sw_put(w, op | ((1u + sources) << 24));
  sw_put(w, (number == 255u ? sw_reg(GS_T_COLOUR_OUT, 0) : sw_reg(GS_T_TEMP, number)) | (mask << 16) | (saturate ? 1u << 20 : 0u));
  if (sources > 0) sw_put(w, sw_token(a));
  if (sources > 1) sw_put(w, sw_token(b));
  if (sources > 2) sw_put(w, sw_token(c));
}

/* Emits one Glide combine (function, factor, invert) of `local` and `other` into `dst` with `mask` (0xF or 0x7 or 0x8). `alpha` says the
 * result is a scalar alpha (the operands are already alpha; factors use their .w). `texel` is the texture result for FBI's TEXTURE_ALPHA
 * factor. Scratch temps r1, r2, r3, r4 are used. */
static void sw_combine(GlideWriter *w, unsigned func, unsigned factor, int invert, GlideSrc local, GlideSrc other, GlideSrc texel, int alpha,
                       unsigned dst, unsigned mask) {
  GlideSrc zero = sw_num(GS_ZERO), one = sw_num(GS_ONE);
  unsigned zero_other = func == 0 || func == 1 || func == 2;
  unsigned minus_local = func == 9 || func == 0x10;
  unsigned sub_local = func == 6 || func == 7 || func == 8;
  unsigned add_col = func == 1 || func == 4 || func == 7 || func == 9;
  unsigned add_alpha = func == 2 || func == 5 || func == 8 || func == 0x10;
  GlideSrc la = alpha ? sw_alpha(local) : local;
  GlideSrc oa = alpha ? sw_alpha(other) : other;
  unsigned low = factor & 7u;
  int comp = (factor & 8u) != 0;
  GlideSrc sel = zero;
  switch (low) {
    case 1: sel = alpha ? la : local; break;
    case 2: sel = sw_alpha(other); break;
    case 3: sel = sw_alpha(local); break;
    case 4: sel = sw_alpha(texel); break;
    case 5: sel = sw_src(GS_T_CONST, 3, GS_XYZW); break;
    default: sel = zero; break;
  }
  /* Factor in r3. */
  if (comp) {
    sw_instr(w, GS_I_SUB, 3, 0xF, 0, 2, one, sel, zero);
  } else {
    sw_instr(w, GS_I_MOV, 3, 0xF, 0, 1, sel, zero, zero);
  }
  /* Base in r1: other - local or other, or zero. */
  if (zero_other) sw_instr(w, GS_I_MOV, 1, 0xF, 0, 1, zero, zero, zero);
  else if (minus_local) sw_instr(w, GS_I_SUB, 1, 0xF, 0, 2, zero, la, zero);
  else if (sub_local) sw_instr(w, GS_I_SUB, 1, 0xF, 0, 2, oa, la, zero);
  else sw_instr(w, GS_I_MOV, 1, 0xF, 0, 1, oa, zero, zero);
  /* Result in r2 = base * factor + (add operand or 0). */
  GlideSrc add = zero;
  if (add_alpha) add = sw_alpha(local);
  else if (add_col) add = local;
  if (add_col || add_alpha) sw_instr(w, GS_I_MAD, 2, 0xF, 0, 3, sw_temp(1), sw_temp(3), add);
  else sw_instr(w, GS_I_MUL, 2, 0xF, 0, 2, sw_temp(1), sw_temp(3), zero);
  if (invert) sw_instr(w, GS_I_SUB, 4, 0xF, 0, 2, one, sw_temp(2), zero);
  else sw_instr(w, GS_I_MOV, 4, 0xF, 0, 1, sw_temp(2), zero, zero);
  sw_instr(w, GS_I_MOV, dst, mask, 1, 1, sw_temp(4), zero, zero);
}

static int glide_shader_tokens(const GlideShaderKey *k, uint32_t *out, unsigned capacity) {
  GlideWriter w = {out, 0, capacity, 0};
  static const float def1[4] = {0.5f, 1.0f, 4.0f, 0.0f};
  static const float def3[4] = {0.5f, 0.00001f, 0.0f, 1.0f};
  sw_put(&w, 0xFFFF0200u);      /* ps_2_0 */
  sw_put(&w, GS_I_DEF | (5u << 24));
  sw_put(&w, sw_reg(GS_T_CONST, 1) | (0xFu << 16));
  for (int i = 0; i < 4; ++i) { uint32_t bits; memcpy(&bits, &def1[i], 4); sw_put(&w, bits); }
  sw_put(&w, GS_I_DEF | (5u << 24));
  sw_put(&w, sw_reg(GS_T_CONST, 3) | (0xFu << 16));
  for (int i = 0; i < 4; ++i) { uint32_t bits; memcpy(&bits, &def3[i], 4); sw_put(&w, bits); }
  /* Inputs: v0 diffuse, v1 specular (fog factor in alpha), t0/t1 texture coordinates, t2 (depth in x). */
  static const unsigned dcl_regs[] = {0, 1};
  for (int i = 0; i < 2; ++i) {
    sw_put(&w, GS_I_DCL | (2u << 24)); sw_put(&w, 0x80000000u); sw_put(&w, sw_reg(GS_T_INPUT, dcl_regs[i]) | (0xFu << 16));
  }
  for (int i = 0; i < 3; ++i) {
    sw_put(&w, GS_I_DCL | (2u << 24)); sw_put(&w, 0x80000000u); sw_put(&w, sw_reg(GS_T_COORD, i) | (0xFu << 16));
  }
  if (k->tex_used) {
    for (int i = 0; i < 2; ++i) {
      sw_put(&w, GS_I_DCL | (2u << 24)); sw_put(&w, 0x90000000u); sw_put(&w, sw_reg(GS_T_SAMPLER, i) | (0xFu << 16));
    }
  }
  if (k->tex_used) {
    /* r5 = TMU0's texel; r6 = TMU1's texel; sw_combine's scratch is r1 .. r4, its results go straight to r0. */
    sw_put(&w, GS_I_TEXLD | (1u << 16) | (3u << 24)); sw_put(&w, sw_reg(GS_T_TEMP, 5) | (0xFu << 16));
    sw_put(&w, sw_token(sw_src(GS_T_COORD, 0, GS_XYZW))); sw_put(&w, sw_token(sw_src(GS_T_SAMPLER, 0, GS_XYZW)));
    sw_put(&w, GS_I_TEXLD | (1u << 16) | (3u << 24)); sw_put(&w, sw_reg(GS_T_TEMP, 6) | (0xFu << 16));
    sw_put(&w, sw_token(sw_src(GS_T_COORD, 1, GS_XYZW))); sw_put(&w, sw_token(sw_src(GS_T_SAMPLER, 1, GS_XYZW)));
    /* TMU1 combines its texel with the iterated colour (v0); TMU0 combines its texel with TMU1's result (r0). */
    GlideSrc iter = sw_src(GS_T_INPUT, 0, GS_XYZW);
    sw_combine(&w, k->tmu[1][0], k->tmu[1][1], k->tmu[1][2], sw_temp(6), iter, sw_temp(6), 0, 0, 0x7);
    sw_combine(&w, k->tmu[1][3], k->tmu[1][4], k->tmu[1][5], sw_temp(6), iter, sw_temp(6), 1, 0, 0x8);
    sw_combine(&w, k->tmu[0][0], k->tmu[0][1], k->tmu[0][2], sw_temp(5), sw_temp(0), sw_temp(5), 0, 0, 0x7);
    sw_combine(&w, k->tmu[0][3], k->tmu[0][4], k->tmu[0][5], sw_temp(5), sw_temp(0), sw_temp(5), 1, 0, 0x8);
  } else {
    sw_instr(&w, GS_I_MOV, 0, 0xF, 0, 1, sw_src(GS_T_INPUT, 0, GS_XYZW), sw_src(GS_T_INPUT, 0, GS_XYZW), sw_src(GS_T_INPUT, 0, GS_XYZW));
  }
  GlideSrc iter = sw_src(GS_T_INPUT, 0, GS_XYZW);
  GlideSrc c0 = sw_src(GS_T_CONST, 0, GS_XYZW);
  GlideSrc depth = sw_src(GS_T_COORD, 2, GS_XYZW);
  GlideSrc tex = sw_temp(0);
  GlideSrc local_c = k->color_local == GR_COMBINE_LOCAL_CONSTANT ? c0 : k->color_local == GR_COMBINE_LOCAL_DEPTH ? depth : iter;
  GlideSrc other_c = k->color_other == GR_COMBINE_OTHER_CONSTANT ? c0 : k->color_other == GR_COMBINE_OTHER_TEXTURE ? tex : iter;
  GlideSrc local_a = k->alpha_local == GR_COMBINE_LOCAL_CONSTANT ? c0 : k->alpha_local == GR_COMBINE_LOCAL_DEPTH ? depth : iter;
  GlideSrc other_a = k->alpha_other == GR_COMBINE_OTHER_CONSTANT ? c0 : k->alpha_other == GR_COMBINE_OTHER_TEXTURE ? tex : iter;
  /* The colour half writes r6.xyz, the alpha half r7.w, then r0 gets the result. */
  sw_combine(&w, k->color_func, k->color_factor, k->color_invert, local_c, other_c, tex, 0, 6, 0x7);
  sw_combine(&w, k->alpha_func, k->alpha_factor, k->alpha_invert, sw_alpha(local_a), sw_alpha(other_a), sw_alpha(tex), 1, 7, 0x8);
  sw_instr(&w, GS_I_MOV, 0, 0x7, 0, 1, sw_temp(6), sw_temp(6), sw_temp(6));
  sw_instr(&w, GS_I_MOV, 0, 0x8, 0, 1, sw_temp(7), sw_temp(7), sw_temp(7));
  if (k->chroma) {
    /* Kill a pixel whose RGB equals the chroma key: dp3(diff,diff) - tiny < 0 only for an exact match (components are 8-bit values / 255). */
    GlideSrc tmp = sw_temp(1);
    sw_instr(&w, GS_I_SUB, 1, 0xF, 0, 2, sw_temp(0), sw_src(GS_T_CONST, 2, GS_XYZW), tmp);
    sw_instr(&w, GS_I_DP3, 2, 0xF, 0, 2, sw_temp(1), sw_temp(1), tmp);
    sw_instr(&w, GS_I_SUB, 2, 0xF, 0, 2, sw_temp(2), sw_src(GS_T_CONST, 3, GS_SWIZZLE(1, 1, 1, 1)), tmp);
    sw_put(&w, GS_I_TEXKILL | (1u << 24)); sw_put(&w, sw_reg(GS_T_TEMP, 2) | (0xFu << 16));
  }
  sw_instr(&w, GS_I_MOV, 255u, 0xF, 0, 1, sw_temp(0), sw_temp(0), sw_temp(0));
  sw_put(&w, 0x0000FFFFu);
  return w.failed ? 0 : (int)w.count;
}

static void glide_make_shader(const GlideShaderKey *k) {
  if (g.shader_valid && memcmp(k, &g.shader_key, sizeof *k) == 0) return;
  uint32_t tokens[512];
  int count = glide_shader_tokens(k, tokens, sizeof tokens / sizeof tokens[0]);
  if (!count) return;
  IDirect3DPixelShader9 *ps = NULL;
  g.shader_key = *k;
  g.shader_valid = 1;
  if (!g.dev) return;
  if (FAILED(IDirect3DDevice9_CreatePixelShader(g.dev, (const DWORD *)tokens, &ps))) {
    ps = NULL;
  }
  if (g.shader) IDirect3DDevice9_SetPixelShader(g.dev, NULL);
  if (g.shader) IDirect3DPixelShader9_Release(g.shader);
  g.shader = ps;
}

/* ---- textures: upload and bind ----------------------------------------------------------------------------------------------------------- */

static GlideTexEntry *glide_entry(GlideTmuState *t, FxU32 startAddress, GrTexInfo *info, FxU32 evenOdd, int create) {
  for (int i = 0; i < GLIDE_TEX_ENTRIES; ++i) {
    GlideTexEntry *e = &t->entries[i];
    if (e->used && e->startAddress == startAddress) {
      if (create) {
        if (e->info.smallLod != info->smallLod || e->info.largeLod != info->largeLod || e->info.format != info->format || e->info.aspectRatio != info->aspectRatio) {
          for (int l = 0; l < 9; ++l) { mem_free(e->level[l].data); e->level[l].data = NULL; e->level[l].valid = 0; }
          e->info = *info; e->evenOdd = evenOdd;
          if (e->d3dtex) { IDirect3DTexture9_Release(e->d3dtex); e->d3dtex = NULL; }
          e->dirty = 1;
        }
      }
      return e;
    }
  }
  if (!create) return NULL;
  for (int i = 0; i < GLIDE_TEX_ENTRIES; ++i) {
    GlideTexEntry *e = &t->entries[i];
    if (!e->used) {
      memset(e, 0, sizeof *e);
      e->used = 1;
      e->startAddress = startAddress;
      e->info = *info;
      e->info.data = NULL;
      e->evenOdd = evenOdd;
      e->dirty = 1;
      return e;
    }
  }
  return NULL;
}

static void glide_entry_level(GlideTexEntry *e, int lod, const void *data, int width, int height) {
  if (lod < 0 || lod > 8) return;
  GlideLevel *lv = &e->level[lod];
  uint32_t bytes = (uint32_t)width * (uint32_t)height * (glide_format_16bit(e->info.format) ? 2u : 1u);
  if (bytes < 8) bytes = 8;
  FxU8 *copy = mem_alloc(bytes);
  if (!copy) return;
  memset(copy, 0, bytes);
  if (data) memcpy(copy, data, bytes);
  mem_free(lv->data);
  lv->data = copy;
  lv->valid = 1;
  lv->width = width;
  lv->height = height;
  e->dirty = 1;
}

static void glide_entry_invalidate_overlapping(GlideTmuState *t, FxU32 start, FxU32 size) {
  for (int i = 0; i < GLIDE_TEX_ENTRIES; ++i) {
    GlideTexEntry *e = &t->entries[i];
    if (!e->used) continue;
    FxU32 esize = glide_tex_mem_required(e->info.smallLod, e->info.largeLod, e->info.aspectRatio, e->info.format, e->evenOdd);
    if (start < e->startAddress + esize && e->startAddress < start + size) {
      for (int l = 0; l < 9; ++l) { mem_free(e->level[l].data); e->level[l].data = NULL; e->level[l].valid = 0; }
      if (e->d3dtex) { IDirect3DTexture9_Release(e->d3dtex); e->d3dtex = NULL; }
      e->used = 0;
    }
  }
}

/* Converts and uploads the levels of an entry to a D3D texture (cached by dirty/palette generation). */
static IDirect3DTexture9 *glide_upload_entry(GlideTmuState *t, GlideTexEntry *e) {
  if (!g.dev || !e) return g.white;
  if (e->d3dtex && !e->dirty && e->palette_generation == t->palette_generation) return e->d3dtex;
  int aspect = e->info.aspectRatio < 0 || e->info.aspectRatio > 6 ? GR_ASPECT_1x1 : e->info.aspectRatio;
  int large = e->info.largeLod < 0 || e->info.largeLod > 8 ? 0 : e->info.largeLod;
  int small = e->info.smallLod < 0 || e->info.smallLod > 8 ? 8 : e->info.smallLod;
  if (small < large) small = large;
  int levels = small - large + 1;
  if (levels < 1) levels = 1;
  int baseW = glide_wh[aspect][large].w, baseH = glide_wh[aspect][large].h;
  IDirect3DTexture9 *tex = NULL;
  if (FAILED(IDirect3DDevice9_CreateTexture(g.dev, (UINT)baseW, (UINT)baseH, (UINT)levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, NULL))) return g.white;
  for (int i = 0; i < levels; ++i) {
    int lod = large + i;
    int w = glide_wh[aspect][lod].w, h = glide_wh[aspect][lod].h;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DTexture9_LockRect(tex, (UINT)i, &lr, NULL, 0))) continue;
    GlideLevel *lv = &e->level[lod];
    int srcW = lv->valid ? lv->width : 0, srcH = lv->valid ? lv->height : 0;
    if (srcW > w) srcW = w;
    if (srcH > h) srcH = h;
    FxU8 *dst = (FxU8 *)lr.pBits;
    for (int y = 0; y < h; ++y) {
      uint32_t *row = (uint32_t *)(dst + (SIZE_T)y * (SIZE_T)lr.Pitch);
      for (int x = 0; x < w; ++x) {
        uint32_t texel = 0;
        if (x < srcW && y < srcH && lv->data) {
          if (glide_format_16bit(e->info.format)) {
            /* 16-bit texels are in the byte order the hardware stores: Glide programs pass FxU16 values in host order on x86. */
            texel = ((const uint16_t *)lv->data)[(size_t)y * (size_t)lv->width + (size_t)x];
          } else {
            texel = lv->data[(size_t)y * (size_t)lv->width + (size_t)x];
          }
        } else if (lv->valid) {
          texel = 0;      /* (past the downloaded part of a partial level) */
        }
        uint32_t argb = glide_texel_to_a8r8g8b8(e->info.format, texel, t->palette.data);
        if (t->ncc == 0 && (e->info.format == GR_TEXFMT_YIQ_422 || e->info.format == GR_TEXFMT_AYIQ_8422)) {
          /* (the NCC table is the hardware's YIQ to RGB conversion; the host's fast path uses Y only - see docs/Glide.md) */
        }
        row[x] = argb;
      }
    }
    IDirect3DTexture9_UnlockRect(tex, (UINT)i);
  }
  if (e->d3dtex) IDirect3DTexture9_Release(e->d3dtex);
  e->d3dtex = tex;
  e->dirty = 0;
  e->palette_generation = t->palette_generation;
  return tex;
}

static void glide_bind_tmus(void) {
  for (int i = 0; i < 2; ++i) {
    GlideTmuState *t = &g.tmu[i];
    IDirect3DTexture9 *tex = g.white;
    if (t->has_source) {
      GlideTexEntry *e = glide_entry(t, t->source_address, &t->source_info, t->source_evenodd, 0);
      if (e) tex = glide_upload_entry(t, e);
    }
    if (t->bound_tex != tex) {
      glide_set_tex((DWORD)i, tex);
      t->bound_tex = tex;
    }
    DWORD minf = t->minfilter == GR_TEXTUREFILTER_BILINEAR ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    DWORD magf = t->magfilter == GR_TEXTUREFILTER_BILINEAR ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    DWORD mipf = t->mmap == GR_MIPMAP_DISABLE ? D3DTEXF_NONE : (t->lodblend ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    if (t->mmap == GR_MIPMAP_NEAREST_DITHER) mipf = t->lodblend ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    glide_set_sampler((DWORD)i, D3DSAMP_MINFILTER, minf);
    glide_set_sampler((DWORD)i, D3DSAMP_MAGFILTER, magf);
    glide_set_sampler((DWORD)i, D3DSAMP_MIPFILTER, mipf);
    glide_set_sampler((DWORD)i, D3DSAMP_ADDRESSU, t->clamp_s == GR_TEXTURECLAMP_CLAMP ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP);
    glide_set_sampler((DWORD)i, D3DSAMP_ADDRESSV, t->clamp_t == GR_TEXTURECLAMP_CLAMP ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP);
    float bias = t->lodbias;
    DWORD bits;
    memcpy(&bits, &bias, 4);
    glide_set_sampler((DWORD)i, D3DSAMP_MIPMAPLODBIAS, bits);
    glide_set_sampler((DWORD)i, D3DSAMP_MAXMIPLEVEL, 0);
  }
}

/* ---- rendering state --------------------------------------------------------------------------------------------------------------------- */

static void glide_apply_state(int draw_depth) {
  if (!g.dev) return;
  DWORD cmask = (g.color_mask_rgb ? (D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE) : 0) |
                (g.color_mask_alpha ? D3DCOLORWRITEENABLE_ALPHA : 0);
  glide_set_rs(D3DRS_COLORWRITEENABLE, cmask);
  FxBool blend = !(g.blend_rgb_sf == GR_BLEND_ONE && g.blend_rgb_df == GR_BLEND_ZERO && g.blend_a_sf == GR_BLEND_ONE && g.blend_a_df == GR_BLEND_ZERO);
  glide_set_rs(D3DRS_ALPHABLENDENABLE, blend ? TRUE : FALSE);
  if (blend) {
    glide_set_rs(D3DRS_SRCBLEND, glide_blend(g.blend_rgb_sf, 0));
    glide_set_rs(D3DRS_DESTBLEND, glide_blend(g.blend_rgb_df, 1));
    FxBool sep = g.blend_a_sf != g.blend_rgb_sf || g.blend_a_df != g.blend_rgb_df;
    glide_set_rs(D3DRS_SEPARATEALPHABLENDENABLE, sep ? TRUE : FALSE);
    if (sep) {
      glide_set_rs(D3DRS_SRCBLENDALPHA, glide_blend(g.blend_a_sf, 0));
      glide_set_rs(D3DRS_DESTBLENDALPHA, glide_blend(g.blend_a_df, 1));
    }
  }
  glide_set_rs(D3DRS_ALPHATESTENABLE, g.alpha_func_cmp != GR_CMP_ALWAYS ? TRUE : FALSE);
  glide_set_rs(D3DRS_ALPHAFUNC, glide_cmp(g.alpha_func_cmp));
  glide_set_rs(D3DRS_ALPHAREF, (DWORD)(g.alpha_ref & 0xFF));
  FxBool depth = g.depth_mode != GR_DEPTHBUFFER_DISABLE;
  FxBool wbuf = g.depth_mode == GR_DEPTHBUFFER_WBUFFER || g.depth_mode == GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS;
  glide_set_rs(D3DRS_ZENABLE, depth ? (wbuf ? D3DZB_USEW : D3DZB_TRUE) : D3DZB_FALSE);
  glide_set_rs(D3DRS_ZFUNC, glide_cmp(g.depth_func));
  glide_set_rs(D3DRS_ZWRITEENABLE, (depth && g.depth_mask) ? TRUE : FALSE);
  float bias = (float)g.depth_bias / 65536.0f;
  DWORD bias_bits;
  memcpy(&bias_bits, &bias, 4);
  glide_set_rs(D3DRS_DEPTHBIAS, bias_bits);
  glide_set_rs(D3DRS_SLOPESCALEDEPTHBIAS, 0);
  glide_set_rs(D3DRS_CULLMODE, g.cull == GR_CULL_NEGATIVE ? D3DCULL_CCW : g.cull == GR_CULL_POSITIVE ? D3DCULL_CW : D3DCULL_NONE);
  FxBool fog = g.fog_mode != GR_FOG_DISABLE;
  glide_set_rs(D3DRS_FOGENABLE, fog ? TRUE : FALSE);
  if (fog) {
    glide_set_rs(D3DRS_FOGCOLOR, (DWORD)g.fog_color);
    glide_set_rs(D3DRS_FOGTABLEMODE, D3DFOG_NONE);
    glide_set_rs(D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
  }
  glide_set_rs(D3DRS_SCISSORTESTENABLE, TRUE);
  RECT rc;
  int top = (int)g.height - (int)g.clip_y1, bottom = (int)g.height - (int)g.clip_y0;
  if (top < 0) top = 0;
  if (bottom > (int)g.height) bottom = (int)g.height;
  rc.left = (LONG)g.clip_x0; rc.right = (LONG)g.clip_x1; rc.top = (LONG)top; rc.bottom = (LONG)bottom;
  if (rc.right < rc.left) rc.right = rc.left;
  if (rc.bottom < rc.top) rc.bottom = rc.top;
  IDirect3DDevice9_SetScissorRect(g.dev, &rc);
  glide_set_rs(D3DRS_LIGHTING, FALSE);
  glide_set_rs(D3DRS_SPECULARENABLE, FALSE);
  glide_set_rs(D3DRS_DITHERENABLE, FALSE);
  glide_set_rs(D3DRS_AMBIENT, 0);
  if (draw_depth) {
    glide_bind_tmus();
    GlideShaderKey k;
    memset(&k, 0, sizeof k);
    k.color_func = (FxU8)g.color_func; k.color_factor = (FxU8)g.color_factor; k.color_local = (FxU8)g.color_local; k.color_other = (FxU8)g.color_other;
    k.color_invert = g.color_invert != 0;
    k.alpha_func = (FxU8)g.alpha_func; k.alpha_factor = (FxU8)g.alpha_factor; k.alpha_local = (FxU8)g.alpha_local; k.alpha_other = (FxU8)g.alpha_other;
    k.alpha_invert = g.alpha_invert != 0;
    for (int i = 0; i < 2; ++i) {
      k.tmu[i][0] = (FxU8)g.tmu[i].rgb_func; k.tmu[i][1] = (FxU8)g.tmu[i].rgb_factor; k.tmu[i][2] = g.tmu[i].rgb_invert != 0;
      k.tmu[i][3] = (FxU8)g.tmu[i].alpha_func; k.tmu[i][4] = (FxU8)g.tmu[i].alpha_factor; k.tmu[i][5] = g.tmu[i].alpha_invert != 0;
    }
    k.tex_used = (g.color_other == GR_COMBINE_OTHER_TEXTURE || g.alpha_other == GR_COMBINE_OTHER_TEXTURE ||
                  (g.color_factor & 7) == GR_COMBINE_FACTOR_TEXTURE_ALPHA || (g.alpha_factor & 7) == GR_COMBINE_FACTOR_TEXTURE_ALPHA ||
                  (g.color_factor & 7) == GR_COMBINE_FACTOR_TEXTURE_RGB || (g.alpha_factor & 7) == GR_COMBINE_FACTOR_TEXTURE_RGB) ? 1 : 0;
    k.chroma = (g.chroma_mode == GR_CHROMAKEY_ENABLE);
    glide_make_shader(&k);
    IDirect3DDevice9_SetPixelShader(g.dev, g.shader);
    float c0[4] = {g.constant_rgba[0], g.constant_rgba[1], g.constant_rgba[2], g.constant_rgba[3]};
    IDirect3DDevice9_SetPixelShaderConstantF(g.dev, 0, c0, 1);
    float c2[4] = {(float)((g.chroma_value >> 16) & 0xFF) / 255.0f, (float)((g.chroma_value >> 8) & 0xFF) / 255.0f,
                   (float)(g.chroma_value & 0xFF) / 255.0f, 1.0f};
    if (!(c2[0] >= 0.0f && c2[0] <= 1.0f)) memcpy(c2, k_zero4, sizeof c2);
    IDirect3DDevice9_SetPixelShaderConstantF(g.dev, 2, c2, 1);
  }
}

/* ---- vertices ---------------------------------------------------------------------------------------------------------------------------- */

typedef struct GlideD3DVertex {
  float x, y, z, rhw;
  D3DCOLOR diffuse, specular;
  float u0, v0, u1, v1, u2, v2;
} GlideD3DVertex;

typedef struct GlideTmuScale { float s, t; } GlideTmuScale;

static float glide_clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static D3DCOLOR glide_color(float r, float g_, float b, float a) {
  DWORD R = (DWORD)(glide_clamp01(r) * 255.0f + 0.5f), G = (DWORD)(glide_clamp01(g_) * 255.0f + 0.5f), B = (DWORD)(glide_clamp01(b) * 255.0f + 0.5f),
        A = (DWORD)(glide_clamp01(a) * 255.0f + 0.5f);
  return (A << 24) | (R << 16) | (G << 8) | B;
}

static void glide_tmu_scales(GlideTmuScale out[2]) {
  for (int i = 0; i < 2; ++i) {
    out[i].s = 1.0f / 256.0f;
    out[i].t = 1.0f / 256.0f;
    if (g.tmu[i].has_source) {
      int aspect = g.tmu[i].source_info.aspectRatio;
      int large = g.tmu[i].source_info.largeLod;
      if (aspect < 0 || aspect > 6) aspect = GR_ASPECT_1x1;
      if (large < 0 || large > 8) large = 0;
      float w = (float)glide_wh[aspect][large].w, h = (float)glide_wh[aspect][large].h;
      out[i].s = 1.0f / (w >= h ? 256.0f : 256.0f * w / h);
      out[i].t = 1.0f / (h >= w ? 256.0f : 256.0f * h / w);
    }
  }
}

static void glide_make_vertex(const GrVertex *v, const GlideTmuScale scale[2], GlideD3DVertex *out) {
  float y = g.origin == GR_ORIGIN_LOWER_LEFT ? (float)g.height - v->y : v->y;
  out->x = v->x;
  out->y = y;
  FxBool wbuf = g.depth_mode == GR_DEPTHBUFFER_WBUFFER || g.depth_mode == GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS;
  out->z = wbuf ? v->oow : v->ooz / 65535.0f;
  if (!(out->z >= 0.0f)) out->z = 0.0f;
  if (out->z > 1.0f) out->z = 1.0f;
  out->rhw = v->oow > 0.0f ? v->oow : 1.0f;
  out->diffuse = glide_color(v->r / 255.0f, v->g / 255.0f, v->b / 255.0f, v->a / 255.0f);
  float fog_factor = 1.0f;
  if (g.fog_mode != GR_FOG_DISABLE) {
    GrFogMode_t mode = (GrFogMode_t)(g.fog_mode & 0xFF);
    FxU8 fog = 0;
    if (mode == GR_FOG_WITH_TABLE) {
      float oow = v->oow > 0.0f ? v->oow : 0.0f;
      fog = glide_fog_for_w(g.fog_table, glide_w_from_oow(oow));
    } else if (mode == GR_FOG_WITH_ITERATED_ALPHA) {
      float alpha = v->a < 0.0f ? 0.0f : v->a > 255.0f ? 255.0f : v->a;
      fog = (FxU8)(alpha + 0.5f);
    } else if (mode == GR_FOG_WITH_ITERATED_Z) {
      float z = v->ooz < 0.0f ? 0.0f : v->ooz > 65535.0f ? 65535.0f : v->ooz;
      fog = (FxU8)(z / 65535.0f * 255.0f + 0.5f);
    }
    if (g.fog_mode & GR_FOG_MULT2) fog = (FxU8)(fog > 127 ? 255 : (int)fog * 2);
    if (g.fog_mode & GR_FOG_ADD2) fog = (FxU8)(fog < 128 ? 0 : ((int)fog - 128) * 2);
    fog_factor = 1.0f - (float)fog / 255.0f;
  }
  out->specular = ((DWORD)(glide_clamp01(fog_factor) * 255.0f + 0.5f)) << 24;
  for (int i = 0; i < 2; ++i) {
    float oow = v->tmuvtx[i].oow != 0.0f ? v->tmuvtx[i].oow : out->rhw;
    float s = oow != 0.0f ? v->tmuvtx[i].sow / oow : 0.0f;
    float t = oow != 0.0f ? v->tmuvtx[i].tow / oow : 0.0f;
    float u = s * scale[i].s, tv = t * scale[i].t;
    if (i == 0) { out->u0 = u; out->v0 = tv; } else { out->u1 = u; out->v1 = tv; }
  }
  out->u2 = out->z;      /* t2.x carries the depth for GR_COMBINE_LOCAL_DEPTH */
  out->v2 = 0.0f;
}

/* ---- draws ------------------------------------------------------------------------------------------------------------------------------- */

static void glide_draw_triangle(const GrVertex *a, const GrVertex *b, const GrVertex *c) {
  if (!g.dev || !g.open) return;
  g.tris_processed++;
  /* Clip in Glide coordinates against the clip window (in the window's own coordinate space: lower-left = x from left, y from bottom). */
  float minx = (float)g.clip_x0, maxx = (float)g.clip_x1, miny = (float)g.clip_y0, maxy = (float)g.clip_y1;
  GrVertex in[3] = {*a, *b, *c}, out[8];
  /* (for upper-left origin the clip y is measured from the top; Glide clips in screen coordinates the same way) */
  int count = glide_clip_triangle(in, 3, minx, miny, maxx, maxy, out);
  if (count < 3) return;
  g.tris_drawn++;
  g.perf.pixelsIn += 0;      /* (filled from DrawPrimitiveUP's counter is not available; the draw's triangles are counted) */
  glide_apply_state(1);
  GlideTmuScale scale[2];
  glide_tmu_scales(scale);
  GlideD3DVertex v[8];
  for (int i = 0; i < count; ++i) glide_make_vertex(&out[i], scale, &v[i]);
  IDirect3DDevice9_SetFVF(g.dev, GLIDE_D3D_FVF);
  IDirect3DDevice9_DrawPrimitiveUP(g.dev, D3DPT_TRIANGLEFAN, (UINT)(count - 2), v, sizeof(GlideD3DVertex));
  g.draw_calls++;
}

static void glide_draw_line(const GrVertex *a, const GrVertex *b) {
  if (!g.dev || !g.open) return;
  GrVertex c0, c1;
  if (!glide_clip_line(a, b, (float)g.clip_x0, (float)g.clip_y0, (float)g.clip_x1, (float)g.clip_y1, &c0, &c1)) return;
  glide_apply_state(1);
  GlideTmuScale scale[2];
  glide_tmu_scales(scale);
  GlideD3DVertex v[2];
  glide_make_vertex(&c0, scale, &v[0]);
  glide_make_vertex(&c1, scale, &v[1]);
  IDirect3DDevice9_SetFVF(g.dev, GLIDE_D3D_FVF);
  IDirect3DDevice9_DrawPrimitiveUP(g.dev, D3DPT_LINELIST, 1, v, sizeof(GlideD3DVertex));
}

static void glide_draw_point(const GrVertex *p) {
  if (!g.dev || !g.open) return;
  if (p->x < (float)g.clip_x0 || p->x > (float)g.clip_x1 || p->y < (float)g.clip_y0 || p->y > (float)g.clip_y1) return;
  glide_apply_state(1);
  GlideTmuScale scale[2];
  glide_tmu_scales(scale);
  GlideD3DVertex v;
  glide_make_vertex(p, scale, &v);
  IDirect3DDevice9_SetFVF(g.dev, GLIDE_D3D_FVF);
  IDirect3DDevice9_DrawPrimitiveUP(g.dev, D3DPT_POINTLIST, 1, &v, sizeof(GlideD3DVertex));
}

/* The polygons are triangle fans in Glide (the index list is ignored by the hardware's triangles; Glide draws a fan from vertex 0). */
static void glide_draw_polygon(int nverts, const int ilist[], const GrVertex vlist[]) {
  if (nverts < 3 || !vlist) return;
  (void)ilist;
  for (int i = 1; i + 1 < nverts; ++i) glide_draw_triangle(&vlist[0], &vlist[i], &vlist[i + 1]);
}

/* ---- SSE-style utilities ----------------------------------------------------------------------------------------------------------------- */

static void glide_default_state(void) {
  GlideTmuState saved_t[2];
  memcpy(saved_t, g.tmu, sizeof saved_t);
  memset(&g.tmu, 0, sizeof g.tmu);
  for (int i = 0; i < 2; ++i) {
    g.tmu[i].clamp_s = g.tmu[i].clamp_t = GR_TEXTURECLAMP_WRAP;
    g.tmu[i].minfilter = g.tmu[i].magfilter = GR_TEXTUREFILTER_POINT_SAMPLED;
    g.tmu[i].mmap = GR_MIPMAP_DISABLE;
    g.tmu[i].lodbias = 0.0f;
    g.tmu[i].detail_scale = 1;
    g.tmu[i].detail_max = 1.0f;
    g.tmu[i].rgb_func = GR_COMBINE_FUNCTION_ZERO;
    g.tmu[i].alpha_func = GR_COMBINE_FUNCTION_ZERO;
    g.tmu[i].rgb_factor = GR_COMBINE_FACTOR_NONE;
    g.tmu[i].alpha_factor = GR_COMBINE_FACTOR_NONE;
  }
  g.color_func = GR_COMBINE_FUNCTION_SCALE_OTHER;
  g.color_factor = GR_COMBINE_FACTOR_ONE;
  g.color_local = GR_COMBINE_LOCAL_ITERATED;
  g.color_other = GR_COMBINE_OTHER_ITERATED;
  g.color_invert = FXFALSE;
  g.alpha_func = GR_COMBINE_FUNCTION_SCALE_OTHER;
  g.alpha_factor = GR_COMBINE_FACTOR_ONE;
  g.alpha_local = GR_COMBINE_LOCAL_CONSTANT;
  g.alpha_other = GR_COMBINE_OTHER_CONSTANT;
  g.alpha_invert = FXFALSE;
  g.alpha_controls_itrgb = FXFALSE;
  g.constant_color = 0xFFFFFFFFu;
  g.constant_rgba[0] = g.constant_rgba[1] = g.constant_rgba[2] = g.constant_rgba[3] = 1.0f;
  g.blend_rgb_sf = g.blend_a_sf = GR_BLEND_ONE;
  g.blend_rgb_df = g.blend_a_df = GR_BLEND_ZERO;
  g.alpha_func_cmp = GR_CMP_ALWAYS;
  g.alpha_ref = 0;
  g.chroma_mode = GR_CHROMAKEY_DISABLE;
  g.chroma_value = 0;
  g.color_mask_rgb = FXTRUE;
  g.color_mask_alpha = FXFALSE;
  g.cull = GR_CULL_DISABLE;
  g.depth_bias = 0;
  g.depth_func = GR_CMP_ALWAYS;
  g.depth_mode = GR_DEPTHBUFFER_DISABLE;
  g.depth_mask = FXFALSE;
  g.dither = GR_DITHER_4x4;
  g.fog_color = 0;
  g.fog_mode = GR_FOG_DISABLE;
  memset(g.fog_table, 0, sizeof g.fog_table);
  g.gamma = 1.3f;
  g.lfb_color_format = GR_COLORFORMAT_ARGB;
  g.lfb_write_mode = GR_LFBWRITEMODE_ANY;
  g.lfb_bypass = GR_LFBBYPASS_DISABLE;
  g.lfb_origin = GR_ORIGIN_UPPER_LEFT;
  g.lfb_const_alpha = 0xFF;
  g.lfb_const_depth = 0;
  if (g.width && g.height) {
    g.clip_x0 = 0; g.clip_y0 = 0; g.clip_x1 = g.width; g.clip_y1 = g.height;
  }
}

/* ---- device ------------------------------------------------------------------------------------------------------------------------------ */

static LRESULT CALLBACK glide_window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcW(hwnd, msg, wp, lp); }

static const struct { int code; FxU32 w, h; } glide_resolutions[] = {
  {GR_RESOLUTION_320x200, 320, 200}, {GR_RESOLUTION_320x240, 320, 240}, {GR_RESOLUTION_400x256, 400, 256}, {GR_RESOLUTION_512x384, 512, 384},
  {GR_RESOLUTION_640x200, 640, 200}, {GR_RESOLUTION_640x350, 640, 350}, {GR_RESOLUTION_640x400, 640, 400}, {GR_RESOLUTION_640x480, 640, 480},
  {GR_RESOLUTION_800x600, 800, 600}, {GR_RESOLUTION_960x720, 960, 720}, {GR_RESOLUTION_856x480, 856, 480}, {GR_RESOLUTION_512x256, 512, 256},
  {GR_RESOLUTION_1024x768, 1024, 768}, {GR_RESOLUTION_1280x1024, 1280, 1024}, {GR_RESOLUTION_1600x1200, 1600, 1200},
  {GR_RESOLUTION_400x300, 400, 300},
};

static void glide_release_device(void) {
  if (g.dev) IDirect3DDevice9_SetPixelShader(g.dev, NULL);
  if (g.shader) { IDirect3DPixelShader9_Release(g.shader); g.shader = NULL; }
  g.shader_valid = 0;
  for (int i = 0; i < 2; ++i) {
    for (int e = 0; e < GLIDE_TEX_ENTRIES; ++e) {
      if (g.tmu[i].entries[e].d3dtex) { IDirect3DTexture9_Release(g.tmu[i].entries[e].d3dtex); g.tmu[i].entries[e].d3dtex = NULL; }
    }
    g.tmu[i].bound_tex = NULL;
  }
  if (g.white) { IDirect3DTexture9_Release(g.white); g.white = NULL; }
  if (g.readback) { IDirect3DSurface9_Release(g.readback); g.readback = NULL; }
  if (g.dev) { IDirect3DDevice9_Release(g.dev); g.dev = NULL; }
  if (g.d3d) { IDirect3D9_Release(g.d3d); g.d3d = NULL; }
  if (g.d3d9_module) { FreeLibrary(g.d3d9_module); g.d3d9_module = NULL; }
  if (g.own_window) { DestroyWindow((HWND)(UINT_PTR)g.own_window); g.own_window = 0; }
}

static FxBool glide_create_device(FxU32 hwnd, FxU32 w, FxU32 h) {
  WCHAR path[MAX_PATH + 16];
  static const WCHAR file[] = {'\\','d','3','d','9','.','d','l','l',0};
  UINT n = GetSystemDirectoryW(path, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return FXFALSE;
  for (UINT i = 0; i < sizeof file / sizeof file[0]; ++i) path[n + i] = file[i];
  g.d3d9_module = LoadLibraryW(path);
  if (!g.d3d9_module) return FXFALSE;
  typedef IDirect3D9 *(WINAPI *Create9Fn)(UINT);
  Create9Fn create = (Create9Fn)(void *)GetProcAddress(g.d3d9_module, "Direct3DCreate9");
  if (!create) return FXFALSE;
  g.d3d = create(GLIDE_D3D_SDK);
  if (!g.d3d) return FXFALSE;
  HWND window = (HWND)(UINT_PTR)hwnd;
  if (!window || !IsWindow(window)) {
    static ATOM atom;
    if (!atom) {
      WNDCLASSW wc;
      memset(&wc, 0, sizeof wc);
      wc.lpfnWndProc = glide_window_proc;
      wc.hInstance = (HINSTANCE)g_module;
      wc.lpszClassName = L"TcosGlide";
      atom = RegisterClassW(&wc);
    }
    window = CreateWindowExW(0, L"TcosGlide", L"Glide", WS_POPUP | WS_VISIBLE, 0, 0, (int)w, (int)h, NULL, NULL, (HINSTANCE)g_module, NULL);
    g.own_window = (FxU32)(UINT_PTR)window;
  }
  if (!window) return FXFALSE;
  D3DPRESENT_PARAMETERS pp;
  memset(&pp, 0, sizeof pp);
  pp.BackBufferWidth = w;
  pp.BackBufferHeight = h;
  pp.BackBufferFormat = D3DFMT_X8R8G8B8;
  pp.BackBufferCount = 1;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = window;
  pp.Windowed = TRUE;
  pp.EnableAutoDepthStencil = TRUE;
  pp.AutoDepthStencilFormat = D3DFMT_D16;
  pp.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
  HRESULT hr = IDirect3D9_CreateDevice(g.d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                       D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED | D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &g.dev);
  if (FAILED(hr) || !g.dev) {
    /* Retry without the lockable back buffer (some 3D layers only allow it with certain swap effects). */
    g.dev = NULL;
    pp.Flags = 0;
    hr = IDirect3D9_CreateDevice(g.d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                 D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED | D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &g.dev);
  }
  if (FAILED(hr) || !g.dev) return FXFALSE;
  /* 1x1 white texture for TMUs without a source. */
  if (SUCCEEDED(IDirect3DDevice9_CreateTexture(g.dev, 1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g.white, NULL))) {
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(IDirect3DTexture9_LockRect(g.white, 0, &lr, NULL, 0))) {
      *(DWORD *)lr.pBits = 0xFFFFFFFFu;
      IDirect3DTexture9_UnlockRect(g.white, 0);
    }
  }
  D3DVIEWPORT9 vp;
  vp.X = 0; vp.Y = 0; vp.Width = w; vp.Height = h; vp.MinZ = 0.0f; vp.MaxZ = 1.0f;
  IDirect3DDevice9_SetViewport(g.dev, &vp);
  IDirect3DDevice9_SetFVF(g.dev, GLIDE_D3D_FVF);
  IDirect3DDevice9_BeginScene(g.dev);
  return FXTRUE;
}

/* ---- exports: version and state ---------------------------------------------------------------------------------------------------------- */

EXPORT void FX_CALL grGlideInit(void) {
  if (g.initialized) return;
  memset(&g, 0, sizeof g);
  g.current_sst = 0;
  g.initialized = FXTRUE;
  g.origin = GR_ORIGIN_LOWER_LEFT;
  g.clip_x0 = 0; g.clip_y0 = 0; g.clip_x1 = 640; g.clip_y1 = 480;
  for (int i = 0; i < 2; ++i) g.tmu[i].palette_generation = 1;
  glide_default_state();
}
EXPORT void FX_CALL grGlideShutdown(void) {
  if (!g.initialized) return;
  grSstWinClose();
  glide_release_device();
  g.initialized = FXFALSE;
}
EXPORT void FX_CALL grGlideGetVersion(char version[80]) {
  if (!version) return;
  const char *s = GLIDE_BUILD;
  int i = 0;
  for (; s[i] && i < 79; ++i) version[i] = s[i];
  for (; i < 80; ++i) version[i] = 0;
}
static void glide_save_state(GlideSavedState *s) {
  memset(s, 0, sizeof *s);
  s->origin = g.origin; s->render_buffer = g.render_buffer;
  s->color_func = g.color_func; s->alpha_func = g.alpha_func;
  s->color_factor = g.color_factor; s->alpha_factor = g.alpha_factor;
  s->color_local = g.color_local; s->alpha_local = g.alpha_local;
  s->color_other = g.color_other; s->alpha_other = g.alpha_other;
  s->color_invert = g.color_invert; s->alpha_invert = g.alpha_invert;
  s->alpha_controls_itrgb = g.alpha_controls_itrgb;
  s->constant_color = g.constant_color; memcpy(s->constant_rgba, g.constant_rgba, sizeof s->constant_rgba);
  s->blend_rgb_sf = g.blend_rgb_sf; s->blend_rgb_df = g.blend_rgb_df; s->blend_a_sf = g.blend_a_sf; s->blend_a_df = g.blend_a_df;
  s->alpha_func_cmp = g.alpha_func_cmp; s->alpha_ref = g.alpha_ref;
  s->chroma_mode = g.chroma_mode; s->chroma_value = g.chroma_value;
  s->clip_x0 = g.clip_x0; s->clip_y0 = g.clip_y0; s->clip_x1 = g.clip_x1; s->clip_y1 = g.clip_y1;
  s->color_mask_rgb = g.color_mask_rgb; s->color_mask_alpha = g.color_mask_alpha;
  s->cull = g.cull; s->depth_bias = g.depth_bias; s->depth_func = g.depth_func; s->depth_mode = g.depth_mode;
  s->depth_mask = g.depth_mask; s->dither = g.dither; s->fog_color = g.fog_color; s->fog_mode = g.fog_mode;
  memcpy(s->fog_table, g.fog_table, sizeof s->fog_table);
  s->gamma = g.gamma; s->rgb_write_swizzle_bytes = g.rgb_write_swizzle_bytes; s->rgb_write_swap_words = g.rgb_write_swap_words;
  s->lfb_color_format = g.lfb_color_format; s->lfb_write_mode = g.lfb_write_mode; s->lfb_bypass = g.lfb_bypass;
  s->lfb_origin = g.lfb_origin; s->lfb_const_alpha = g.lfb_const_alpha; s->lfb_const_depth = g.lfb_const_depth;
  s->hint_stw = g.hint_stw; s->hint_fifo = g.hint_fifo;
  for (int i = 0; i < 2; ++i) {
    GlideTmuState *t = &g.tmu[i]; GlideTmuSaved *d = &s->tmu[i];
    d->clamp_s = t->clamp_s; d->clamp_t = t->clamp_t; d->minfilter = t->minfilter; d->magfilter = t->magfilter;
    d->mmap = t->mmap; d->lodblend = t->lodblend; d->lodbias = t->lodbias; d->detail_bias = t->detail_bias;
    d->detail_scale = t->detail_scale; d->detail_max = t->detail_max;
    d->rgb_func = t->rgb_func; d->alpha_func = t->alpha_func; d->rgb_factor = t->rgb_factor; d->alpha_factor = t->alpha_factor;
    d->rgb_invert = t->rgb_invert; d->alpha_invert = t->alpha_invert; d->ncc = t->ncc;
    d->multibase = t->multibase; memcpy(d->multibase_addr, t->multibase_addr, sizeof d->multibase_addr);
    memcpy(d->multibase_evenodd, t->multibase_evenodd, sizeof d->multibase_evenodd);
    memcpy(d->multibase_info, t->multibase_info, sizeof d->multibase_info);
    d->has_source = t->has_source; d->source_address = t->source_address; d->source_evenodd = t->source_evenodd; d->source_info = t->source_info;
  }
}
static void glide_restore_state(const GlideSavedState *s) {
  g.origin = s->origin; g.render_buffer = s->render_buffer;
  g.color_func = s->color_func; g.alpha_func = s->alpha_func;
  g.color_factor = s->color_factor; g.alpha_factor = s->alpha_factor;
  g.color_local = s->color_local; g.alpha_local = s->alpha_local;
  g.color_other = s->color_other; g.alpha_other = s->alpha_other;
  g.color_invert = s->color_invert; g.alpha_invert = s->alpha_invert;
  g.alpha_controls_itrgb = s->alpha_controls_itrgb;
  g.constant_color = s->constant_color; memcpy(g.constant_rgba, s->constant_rgba, sizeof g.constant_rgba);
  g.blend_rgb_sf = s->blend_rgb_sf; g.blend_rgb_df = s->blend_rgb_df; g.blend_a_sf = s->blend_a_sf; g.blend_a_df = s->blend_a_df;
  g.alpha_func_cmp = s->alpha_func_cmp; g.alpha_ref = s->alpha_ref;
  g.chroma_mode = s->chroma_mode; g.chroma_value = s->chroma_value;
  g.clip_x0 = s->clip_x0; g.clip_y0 = s->clip_y0; g.clip_x1 = s->clip_x1; g.clip_y1 = s->clip_y1;
  g.color_mask_rgb = s->color_mask_rgb; g.color_mask_alpha = s->color_mask_alpha;
  g.cull = s->cull; g.depth_bias = s->depth_bias; g.depth_func = s->depth_func; g.depth_mode = s->depth_mode;
  g.depth_mask = s->depth_mask; g.dither = s->dither; g.fog_color = s->fog_color; g.fog_mode = s->fog_mode;
  memcpy(g.fog_table, s->fog_table, sizeof g.fog_table);
  g.gamma = s->gamma; g.rgb_write_swizzle_bytes = s->rgb_write_swizzle_bytes; g.rgb_write_swap_words = s->rgb_write_swap_words;
  g.lfb_color_format = s->lfb_color_format; g.lfb_write_mode = s->lfb_write_mode; g.lfb_bypass = s->lfb_bypass;
  g.lfb_origin = s->lfb_origin; g.lfb_const_alpha = s->lfb_const_alpha; g.lfb_const_depth = s->lfb_const_depth;
  g.hint_stw = s->hint_stw; g.hint_fifo = s->hint_fifo;
  for (int i = 0; i < 2; ++i) {
    GlideTmuState *t = &g.tmu[i]; const GlideTmuSaved *d = &s->tmu[i];
    t->clamp_s = d->clamp_s; t->clamp_t = d->clamp_t; t->minfilter = d->minfilter; t->magfilter = d->magfilter;
    t->mmap = d->mmap; t->lodblend = d->lodblend; t->lodbias = d->lodbias; t->detail_bias = d->detail_bias;
    t->detail_scale = d->detail_scale; t->detail_max = d->detail_max;
    t->rgb_func = d->rgb_func; t->alpha_func = d->alpha_func; t->rgb_factor = d->rgb_factor; t->alpha_factor = d->alpha_factor;
    t->rgb_invert = d->rgb_invert; t->alpha_invert = d->alpha_invert; t->ncc = d->ncc;
    t->multibase = d->multibase; memcpy(t->multibase_addr, d->multibase_addr, sizeof t->multibase_addr);
    memcpy(t->multibase_evenodd, d->multibase_evenodd, sizeof t->multibase_evenodd);
    memcpy(t->multibase_info, d->multibase_info, sizeof t->multibase_info);
    t->has_source = d->has_source; t->source_address = d->source_address; t->source_evenodd = d->source_evenodd; t->source_info = d->source_info;
    t->bound_tex = NULL;
  }
}
EXPORT void FX_CALL grGlideGetState(GrState *state) {
  if (!state) return;
  GlideSavedState s;
  glide_save_state(&s);
  memcpy(*state, &s, sizeof s);
  for (size_t i = sizeof s; i < sizeof(GrState); i += 4) { FxU32 zero = 0; memcpy((FxU8 *)*state + i, &zero, 4); }
}
EXPORT void FX_CALL grGlideSetState(const GrState *state) {
  if (!state) return;
  GlideSavedState s;
  memcpy(&s, *state, sizeof s);
  glide_restore_state(&s);
  if (g.dev) {
    g.shader_valid = FXFALSE;
    glide_apply_state(0);
  }
}
EXPORT void FX_CALL grGlideShamelessPlug(const FxBool on) { (void)on; }
EXPORT void FX_CALL grHints(GrHint_t hintType, FxU32 hintMask) {
  if (hintType == GR_HINT_STWHINT) g.hint_stw = hintMask;
  else if (hintType == GR_HINT_FIFOCHECKHINT) g.hint_fifo = hintMask;
  /* FPUPRECISION, LFB hints and ALLOW_MIPMAP_DITHER have no meaning on this implementation. */
}
EXPORT void FX_CALL grErrorSetCallback(GrErrorCallbackFnc_t fnc) { g.error_cb = fnc; }
EXPORT void FX_CALL grCheckForRoom(FxI32 n) { (void)n; }

/* ---- exports: SST ------------------------------------------------------------------------------------------------------------------------- */

EXPORT FxBool FX_CALL grSstQueryBoards(GrHwConfiguration *hwconfig) {
  if (!hwconfig) return FXFALSE;
  memset(hwconfig, 0, sizeof *hwconfig);
  hwconfig->num_sst = 1;
  hwconfig->SSTs[0].type = GR_SSTTYPE_Voodoo2;
  GrVoodooConfig_t *v = &hwconfig->SSTs[0].sstBoard.VoodooConfig;
  v->fbRam = 4; v->fbiRev = 2; v->nTexelfx = 2; v->sliDetect = FXFALSE;
  v->tmuConfig[0].tmuRev = 2; v->tmuConfig[0].tmuRam = 4;
  v->tmuConfig[1].tmuRev = 2; v->tmuConfig[1].tmuRam = 4;
  return FXTRUE;
}
EXPORT FxBool FX_CALL grSstQueryHardware(GrHwConfiguration *hwconfig) { return grSstQueryBoards(hwconfig); }
EXPORT void FX_CALL grSstSelect(int which_sst) { if (which_sst >= 0 && which_sst < MAX_NUM_SST) g.current_sst = which_sst; }

EXPORT FxBool FX_CALL grSstWinOpen(FxU32 hWnd, GrScreenResolution_t resolution, GrScreenRefresh_t refresh, GrColorFormat_t colorFormat,
                                   GrOriginLocation_t origin, int nColBuffers, int nAuxBuffers) {
  if (!g.initialized) grGlideInit();
  if (g.open) return FXFALSE;
  if (nColBuffers < 1 || nColBuffers > 2) return FXFALSE;
  if (refresh != GR_REFRESH_NONE && refresh != GR_REFRESH_60Hz && refresh != GR_REFRESH_70Hz && refresh != GR_REFRESH_72Hz && refresh != GR_REFRESH_75Hz)
    return FXFALSE;
  if (origin != GR_ORIGIN_UPPER_LEFT && origin != GR_ORIGIN_LOWER_LEFT) return FXFALSE;
  FxU32 w = 0, h = 0;
  if (resolution == GR_RESOLUTION_NONE) { w = 640; h = 480; }
  for (unsigned i = 0; i < sizeof glide_resolutions / sizeof glide_resolutions[0]; ++i) {
    if (glide_resolutions[i].code == (int)resolution) { w = glide_resolutions[i].w; h = glide_resolutions[i].h; break; }
  }
  if (!w || !h) return FXFALSE;
  g.width = w; g.height = h;
  g.hwnd = hWnd;
  g.origin = origin;
  g.colorFormat = colorFormat;
  g.nColBuffers = nColBuffers;
  g.nAuxBuffers = nAuxBuffers;
  g.clip_x0 = 0; g.clip_y0 = 0; g.clip_x1 = w; g.clip_y1 = h;
  if (!glide_create_device(hWnd, w, h)) {
    glide_release_device();
    if (g.error_cb) glide_error("grSstWinOpen: Direct3D 9 device could not be created", FXFALSE);
    return FXFALSE;
  }
  /* Glide's defaults after opening, as gsst.c sets them. */
  grAlphaBlendFunction(GR_BLEND_ONE, GR_BLEND_ZERO, GR_BLEND_ONE, GR_BLEND_ZERO);
  grAlphaTestFunction(GR_CMP_ALWAYS);
  grAlphaTestReferenceValue(0);
  grChromakeyMode(GR_CHROMAKEY_DISABLE);
  grColorCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_ONE, GR_COMBINE_LOCAL_ITERATED, GR_COMBINE_OTHER_ITERATED, FXFALSE);
  grAlphaCombine(GR_COMBINE_FUNCTION_SCALE_OTHER, GR_COMBINE_FACTOR_ONE, GR_COMBINE_LOCAL_NONE, GR_COMBINE_OTHER_CONSTANT, FXFALSE);
  grConstantColorValue(0xFFFFFFFFu);
  grColorMask(FXTRUE, FXFALSE);
  grCullMode(GR_CULL_DISABLE);
  grDepthMask(FXFALSE);
  grDepthBufferFunction(GR_CMP_ALWAYS);
  grDepthBufferMode(GR_DEPTHBUFFER_DISABLE);
  grDitherMode(GR_DITHER_4x4);
  grFogMode(GR_FOG_DISABLE);
  grFogColorValue(0);
  grDepthBiasLevel(0);
  grSstOrigin(origin);
  grGammaCorrectionValue(1.7f);
  for (int i = 0; i < 2; ++i) {
    grTexClampMode(i, GR_TEXTURECLAMP_CLAMP, GR_TEXTURECLAMP_CLAMP);
    grTexDetailControl(i, 0, 1, 1.0f);
    grTexFilterMode(i, GR_TEXTUREFILTER_POINT_SAMPLED, GR_TEXTUREFILTER_POINT_SAMPLED);
    grTexLodBiasValue(i, 0.0f);
    grTexMipMapMode(i, GR_MIPMAP_DISABLE, FXFALSE);
    grTexCombineFunction(i, GR_TEXTURECOMBINE_ZERO);
    grTexCombine(i, GR_COMBINE_FUNCTION_ZERO, GR_COMBINE_FACTOR_NONE, GR_COMBINE_FUNCTION_ZERO, GR_COMBINE_FACTOR_NONE, FXFALSE, FXFALSE);
  }
  grLfbConstantAlpha(0xFF);
  grLfbConstantDepth(0);
  g.perf.pixelsIn = g.perf.chromaFail = g.perf.zFuncFail = g.perf.aFuncFail = g.perf.pixelsOut = 0;
  g.tris_processed = g.tris_drawn = 0;
  g.open = FXTRUE;
  return FXTRUE;
}
EXPORT void FX_CALL grSstWinClose(void) {
  if (!g.open) return;
  grSstIdle();
  g.open = FXFALSE;
  glide_release_device();
  g.width = g.height = 0;
  g.hwnd = 0;
}
EXPORT FxBool FX_CALL grSstControl(FxU32 code) {
  if (code == GR_CONTROL_ACTIVATE || code == GR_CONTROL_DEACTIVATE || code == GR_CONTROL_RESIZE || code == GR_CONTROL_MOVE) return FXTRUE;
  return FXFALSE;
}
EXPORT void FX_CALL grSstOrigin(GrOriginLocation_t origin) {
  if (origin == GR_ORIGIN_UPPER_LEFT || origin == GR_ORIGIN_LOWER_LEFT) g.origin = origin;
}
EXPORT void FX_CALL grSstIdle(void) { if (g.dev) IDirect3DDevice9_EndScene(g.dev); if (g.dev) IDirect3DDevice9_BeginScene(g.dev); }
EXPORT FxBool FX_CALL grSstIsBusy(void) { return FXFALSE; }
EXPORT FxU32 FX_CALL grSstScreenWidth(void) { return g.width; }
EXPORT FxU32 FX_CALL grSstScreenHeight(void) { return g.height; }
EXPORT FxU32 FX_CALL grSstStatus(void) { return 0x0000000Fu; }      /* sw/the FIFO empty and no swap pending (Voodoo status: idle bits set) */
EXPORT FxBool FX_CALL grSstVRetraceOn(void) { return FXTRUE; }
EXPORT FxU32 FX_CALL grSstVideoLine(void) { return 0; }
EXPORT FxBool FX_CALL grSstVidMode(FxU32 mode, FxU32 *info) { (void)mode; if (info) *info = 0; return FXFALSE; }
EXPORT void FX_CALL grSstPerfStats(GrSstPerfStats_t *stats) { if (stats) *stats = g.perf; }
EXPORT void FX_CALL grSstResetPerfStats(void) {
  FxU32 drawn = g.tris_drawn, processed = g.tris_processed;
  memset(&g.perf, 0, sizeof g.perf);
  g.tris_drawn = drawn; g.tris_processed = processed;
}
EXPORT FxBool FX_CALL grSstConfigPipeline(GrChipID_t chip, FxU32 reg, FxU32 value) { (void)chip; (void)reg; (void)value; return FXFALSE; }
EXPORT void FX_CALL grTriStats(FxU32 *trisProcessed, FxU32 *trisDrawn) {
  if (trisProcessed) *trisProcessed = g.tris_processed;
  if (trisDrawn) *trisDrawn = g.tris_drawn;
}
EXPORT void FX_CALL grResetTriStats(void) { g.tris_processed = g.tris_drawn = 0; }
EXPORT void FX_CALL grSplash(float x, float y, float width, float height, FxU32 frame) { (void)x; (void)y; (void)width; (void)height; (void)frame; }
EXPORT void FX_CALL grSstOpen(FxU32 hWnd, GrScreenResolution_t resolution, GrScreenRefresh_t refresh, GrColorFormat_t colorFormat,
                              GrOriginLocation_t origin, int nColBuffers) {
  grSstWinOpen(hWnd, resolution, refresh, colorFormat, origin, nColBuffers, 0);
}
EXPORT void FX_CALL grSstPassthruMode(GrPassthruMode_t mode) { (void)mode; }

/* ---- exports: buffers and state ---------------------------------------------------------------------------------------------------------- */

EXPORT void FX_CALL grBufferClear(GrColor_t color, GrAlpha_t alpha, FxU16 depth) {
  if (!g.dev || !g.open) return;
  D3DCOLOR c = (D3DCOLOR)(((alpha & 0xFF) << 24) | (color & 0x00FFFFFF));
  DWORD flags = 0;
  if (g.color_mask_rgb) flags |= D3DCLEAR_TARGET;
  if (g.depth_mask && g.depth_mode != GR_DEPTHBUFFER_DISABLE) flags |= D3DCLEAR_ZBUFFER;
  if (!flags) return;
  float dz = glide_clear_depth(depth);
  IDirect3DDevice9_Clear(g.dev, 0, NULL, flags, c, dz, 0);
}
EXPORT void FX_CALL grBufferSwap(int swapInterval) {
  (void)swapInterval;
  if (!g.dev || !g.open) return;
  IDirect3DDevice9_EndScene(g.dev);
  IDirect3DDevice9_Present(g.dev, NULL, NULL, NULL, NULL);
  IDirect3DDevice9_BeginScene(g.dev);
  g.swapped = FXTRUE;
}
EXPORT int FX_CALL grBufferNumPending(void) { return 0; }
EXPORT void FX_CALL grRenderBuffer(GrBuffer_t buffer) {
  if (buffer == GR_BUFFER_FRONTBUFFER || buffer == GR_BUFFER_BACKBUFFER) g.render_buffer = (FxU8)buffer;
}

EXPORT void FX_CALL grAlphaBlendFunction(GrAlphaBlendFnc_t rgb_sf, GrAlphaBlendFnc_t rgb_df, GrAlphaBlendFnc_t alpha_sf, GrAlphaBlendFnc_t alpha_df) {
  if (rgb_sf < GR_BLEND_ZERO || rgb_sf > GR_BLEND_ALPHA_SATURATE || rgb_df < GR_BLEND_ZERO || rgb_df > GR_BLEND_ALPHA_SATURATE) return;
  if (alpha_sf != GR_BLEND_ONE && alpha_sf != GR_BLEND_ZERO) alpha_sf = GR_BLEND_ONE;
  if (alpha_df != GR_BLEND_ONE && alpha_df != GR_BLEND_ZERO) alpha_df = GR_BLEND_ZERO;
  g.blend_rgb_sf = rgb_sf; g.blend_rgb_df = rgb_df; g.blend_a_sf = alpha_sf; g.blend_a_df = alpha_df;
}
EXPORT void FX_CALL grAlphaCombine(GrCombineFunction_t function, GrCombineFactor_t factor, GrCombineLocal_t local, GrCombineOther_t other, FxBool invert) {
  if (function < GR_COMBINE_FUNCTION_ZERO || function > GR_COMBINE_FUNCTION_SCALE_MINUS_LOCAL_ADD_LOCAL_ALPHA) return;
  if (local > GR_COMBINE_LOCAL_CONSTANT) local = GR_COMBINE_LOCAL_ITERATED;
  if (other > GR_COMBINE_OTHER_CONSTANT) other = GR_COMBINE_OTHER_ITERATED;
  g.alpha_func = function; g.alpha_factor = factor; g.alpha_local = local; g.alpha_other = other; g.alpha_invert = invert != 0;
}
EXPORT void FX_CALL grAlphaControlsITRGBLighting(FxBool enable) { g.alpha_controls_itrgb = enable != 0; }
EXPORT void FX_CALL grAlphaTestFunction(GrCmpFnc_t function) { if (function >= GR_CMP_NEVER && function <= GR_CMP_ALWAYS) g.alpha_func_cmp = function; }
EXPORT void FX_CALL grAlphaTestReferenceValue(GrAlpha_t value) { g.alpha_ref = value & 0xFF; }
EXPORT void FX_CALL grChromakeyMode(GrChromakeyMode_t mode) { g.chroma_mode = mode == GR_CHROMAKEY_ENABLE ? GR_CHROMAKEY_ENABLE : GR_CHROMAKEY_DISABLE; }
EXPORT void FX_CALL grChromakeyValue(GrColor_t color) { g.chroma_value = color; }
EXPORT void FX_CALL grClipWindow(FxU32 minx, FxU32 miny, FxU32 maxx, FxU32 maxy) {
  if (maxx > g.width) maxx = g.width;
  if (maxy > g.height) maxy = g.height;
  if (minx > maxx) minx = maxx;
  if (miny > maxy) miny = maxy;
  g.clip_x0 = minx; g.clip_y0 = miny; g.clip_x1 = maxx; g.clip_y1 = maxy;
}
EXPORT void FX_CALL grColorCombine(GrCombineFunction_t function, GrCombineFactor_t factor, GrCombineLocal_t local, GrCombineOther_t other, FxBool invert) {
  if (function < GR_COMBINE_FUNCTION_ZERO || function > GR_COMBINE_FUNCTION_SCALE_MINUS_LOCAL_ADD_LOCAL_ALPHA) return;
  if (local > GR_COMBINE_LOCAL_DEPTH) local = GR_COMBINE_LOCAL_ITERATED;
  if (other > GR_COMBINE_OTHER_CONSTANT) other = GR_COMBINE_OTHER_ITERATED;
  g.color_func = function; g.color_factor = factor; g.color_local = local; g.color_other = other; g.color_invert = invert != 0;
}
EXPORT void FX_CALL grColorMask(FxBool rgb, FxBool alpha) { g.color_mask_rgb = rgb != 0; g.color_mask_alpha = alpha != 0; }
EXPORT void FX_CALL grConstantColorValue(GrColor_t value) {
  g.constant_color = value;
  g.constant_rgba[0] = (float)((value >> 16) & 0xFF) / 255.0f;
  g.constant_rgba[1] = (float)((value >> 8) & 0xFF) / 255.0f;
  g.constant_rgba[2] = (float)(value & 0xFF) / 255.0f;
  g.constant_rgba[3] = (float)((value >> 24) & 0xFF) / 255.0f;
}
EXPORT void FX_CALL grConstantColorValue4(float a, float r, float g_, float b) {
  g.constant_rgba[0] = glide_clamp01(r); g.constant_rgba[1] = glide_clamp01(g_); g.constant_rgba[2] = glide_clamp01(b); g.constant_rgba[3] = glide_clamp01(a);
  g.constant_color = (((FxU32)(g.constant_rgba[3] * 255.0f + 0.5f) & 0xFF) << 24) | (((FxU32)(g.constant_rgba[0] * 255.0f + 0.5f) & 0xFF) << 16) |
                     (((FxU32)(g.constant_rgba[1] * 255.0f + 0.5f) & 0xFF) << 8) | ((FxU32)(g.constant_rgba[2] * 255.0f + 0.5f) & 0xFF);
}
EXPORT void FX_CALL grCullMode(GrCullMode_t mode) { if (mode >= GR_CULL_DISABLE && mode <= GR_CULL_POSITIVE) g.cull = mode; }
EXPORT void FX_CALL grDepthBiasLevel(FxI32 level) { g.depth_bias = level; }
EXPORT void FX_CALL grDepthBufferFunction(GrCmpFnc_t function) { if (function >= GR_CMP_NEVER && function <= GR_CMP_ALWAYS) g.depth_func = function; }
EXPORT void FX_CALL grDepthBufferMode(GrDepthBufferMode_t mode) {
  if (mode >= GR_DEPTHBUFFER_DISABLE && mode <= GR_DEPTHBUFFER_WBUFFER_COMPARE_TO_BIAS) g.depth_mode = mode;
}
EXPORT void FX_CALL grDepthMask(FxBool enable) { g.depth_mask = enable != 0; }
EXPORT void FX_CALL grDisableAllEffects(void) {
  grAlphaBlendFunction(GR_BLEND_ONE, GR_BLEND_ZERO, GR_BLEND_ONE, GR_BLEND_ZERO);
  grAlphaTestFunction(GR_CMP_ALWAYS);
  grChromakeyMode(GR_CHROMAKEY_DISABLE);
  grDepthBiasLevel(0);
  grDepthBufferMode(GR_DEPTHBUFFER_DISABLE);
  grFogMode(GR_FOG_DISABLE);
}
EXPORT void FX_CALL grDitherMode(GrDitherMode_t mode) { if (mode >= GR_DITHER_DISABLE && mode <= GR_DITHER_4x4) g.dither = mode; }
EXPORT void FX_CALL grFogColorValue(GrColor_t color) { g.fog_color = color; }
EXPORT void FX_CALL grFogMode(GrFogMode_t mode) { g.fog_mode = mode; }
EXPORT void FX_CALL grFogTable(const GrFog_t table[GR_FOG_TABLE_SIZE]) {
  if (table) memcpy(g.fog_table, table, sizeof g.fog_table);
}
EXPORT void FX_CALL grGammaCorrectionValue(float value) { g.gamma = value; }

/* ---- exports: draws ---------------------------------------------------------------------------------------------------------------------- */

EXPORT void FX_CALL grDrawPoint(const GrVertex *pt) { if (pt) glide_draw_point(pt); }
EXPORT void FX_CALL grDrawLine(const GrVertex *a, const GrVertex *b) { if (a && b) glide_draw_line(a, b); }
EXPORT void FX_CALL grDrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c) { if (a && b && c) glide_draw_triangle(a, b, c); }
EXPORT void FX_CALL grDrawPolygon(int nverts, const int ilist[], const GrVertex vlist[]) { glide_draw_polygon(nverts, ilist, vlist); }
EXPORT void FX_CALL grDrawPlanarPolygon(int nverts, const int ilist[], const GrVertex vlist[]) { glide_draw_polygon(nverts, ilist, vlist); }
EXPORT void FX_CALL grDrawPolygonVertexList(int nverts, const GrVertex vlist[]) { glide_draw_polygon(nverts, NULL, vlist); }
EXPORT void FX_CALL grDrawPlanarPolygonVertexList(int nverts, const GrVertex vlist[]) { glide_draw_polygon(nverts, NULL, vlist); }
EXPORT void FX_CALL grAADrawPoint(const GrVertex *pt) { if (pt) glide_draw_point(pt); }
EXPORT void FX_CALL grAADrawLine(const GrVertex *a, const GrVertex *b) { if (a && b) glide_draw_line(a, b); }
EXPORT void FX_CALL grAADrawTriangle(const GrVertex *a, const GrVertex *b, const GrVertex *c) { if (a && b && c) glide_draw_triangle(a, b, c); }
EXPORT void FX_CALL grAADrawPolygon(int nverts, const int ilist[], const GrVertex vlist[]) { glide_draw_polygon(nverts, ilist, vlist); }
EXPORT void FX_CALL grAADrawPolygonVertexList(int nverts, const GrVertex vlist[]) { glide_draw_polygon(nverts, NULL, vlist); }

/* ---- the rest is in the included parts --------------------------------------------------------------------------------------------------- */

#include "glide2x_tex.inc"
#include "glide2x_util.inc"
